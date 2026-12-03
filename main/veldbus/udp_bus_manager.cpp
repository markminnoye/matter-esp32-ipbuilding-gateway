#include "udp_bus_manager.h"

#include "network_manager.h"
#include "poll_payloads.h"
#include "registry/types.h"
#include "span.h"
#include "state_refresh.h"
#include "veldbus/payloads/dimmer.h"
#include "veldbus/payloads/relay.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace ipbuilding::veldbus {

using ipbuilding::Span;

namespace {
constexpr const char *TAG = "udp_bus";
constexpr int kHubPort = 1001;
constexpr int kMaxDatagram = 256;
constexpr int kInputPollIntervalMs = CONFIG_VELDBUS_POLL_INTERVAL_MS;
constexpr int kActuatorPollIntervalMs = CONFIG_VELDBUS_ACTUATOR_POLL_INTERVAL_MS;
constexpr int kPollTickMs =
    kInputPollIntervalMs < kActuatorPollIntervalMs ? kInputPollIntervalMs : kActuatorPollIntervalMs;
// Deep enough for a Matter level-transition burst (one command per step).
constexpr int kCommandQueueDepth = 16;
// After ETH link-up, lwIP ARP to veldbus modules needs ~2–3 s (field test 2026-07-12).
constexpr int kFieldBusReachabilityTimeoutMs = 5000;
constexpr int kFieldBusProbeIntervalMs = 500;
constexpr int kBootSweepChannelRetries = 3;
// Runtime relay/dimmer status refresh (port of Python ActuatorStateRefresher,
// IPBuilding-Gateway PRs #54/#55): re-read every configured channel every
// 5 min and once 0.5 s after the last wall-button event, one query per 90 ms.
constexpr int kStateRefreshIntervalMs = 300000;
constexpr int kStateRefreshAfterButtonMs = 500;
constexpr int kStateRefreshQueryPacingMs = 90;

struct OutboundCommand {
    char ip[16];
    uint8_t payload[kMaxDatagram];
    size_t length = 0;
};

registry::DeviceRegistry *s_registry = nullptr;
int s_socket = -1;
TaskHandle_t s_poll_task = nullptr;
TaskHandle_t s_rx_task = nullptr;
QueueHandle_t s_command_queue = nullptr;
bool s_running = false;
TickType_t s_next_input_poll = 0;
TickType_t s_next_actuator_poll = 0;
std::vector<RefreshQuery> s_refresh_queries;
RefreshScheduler s_refresh(pdMS_TO_TICKS(kStateRefreshIntervalMs), pdMS_TO_TICKS(kStateRefreshAfterButtonMs),
                           pdMS_TO_TICKS(kStateRefreshQueryPacingMs));
// Set by rx_task on a B-…E event, consumed by poll_task (the scheduler's owner).
std::atomic<bool> s_button_event_seen{false};
std::atomic<TickType_t> s_button_event_tick{0};

bool parse_ipv4(const char *text, in_addr_t *out)
{
    in_addr addr = {};
    if (inet_aton(text, &addr) == 0) {
        return false;
    }
    *out = addr.s_addr;
    return true;
}

esp_err_t send_datagram(const char *module_ip, Span<const uint8_t> payload)
{
    if (s_socket < 0 || payload.empty()) {
        return ESP_ERR_INVALID_STATE;
    }

    sockaddr_in dest = {};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(kHubPort);
    in_addr_t addr = 0;
    if (!parse_ipv4(module_ip, &addr)) {
        ESP_LOGW(TAG, "Invalid module IP: %s", module_ip);
        return ESP_ERR_INVALID_ARG;
    }
    dest.sin_addr.s_addr = addr;

    const int sent = sendto(s_socket, payload.data(), payload.size(), 0, reinterpret_cast<sockaddr *>(&dest),
                            sizeof(dest));
    if (sent < 0) {
        ESP_LOGW(TAG, "sendto %s failed: errno=%d", module_ip, errno);
        return ESP_FAIL;
    }

    ESP_LOGD(TAG, "UDP send %s (%d bytes)", module_ip, static_cast<int>(payload.size()));
    return ESP_OK;
}

// Discard any datagrams already queued on the bound socket (stale probe/poll replies).
void drain_udp_rx_socket()
{
    std::vector<uint8_t> buffer(kMaxDatagram);
    while (true) {
        sockaddr_in source = {};
        socklen_t source_len = sizeof(source);
        const int received = recvfrom(s_socket, buffer.data(), buffer.size(), MSG_DONTWAIT,
                                      reinterpret_cast<sockaddr *>(&source), &source_len);
        if (received < 0) {
            break;
        }
    }
}

std::string format_payload_preview(Span<const uint8_t> data, std::size_t max_len = 48)
{
    if (data.empty()) {
        return "(empty)";
    }

    const std::size_t len = data.size() > max_len ? max_len : data.size();
    bool printable = true;
    for (std::size_t i = 0; i < len; ++i) {
        const uint8_t byte = data[i];
        if (byte < 0x20 || byte > 0x7E) {
            printable = false;
            break;
        }
    }

    if (printable) {
        std::string text(reinterpret_cast<const char *>(data.data()), len);
        if (data.size() > max_len) {
            text += "…";
        }
        return text;
    }

    std::string hex;
    hex.reserve(len * 2 + 4);
    for (std::size_t i = 0; i < len; ++i) {
        char buf[4] = {};
        snprintf(buf, sizeof(buf), "%02x", data[i]);
        hex += buf;
    }
    if (data.size() > max_len) {
        hex += "…";
    }
    return hex;
}

std::string format_poll_payload(Span<const uint8_t> payload)
{
    return format_payload_preview(payload, 16);
}

void drain_command_queue()
{
    if (s_command_queue == nullptr) {
        return;
    }

    OutboundCommand queued = {};
    while (xQueueReceive(s_command_queue, &queued, 0) == pdTRUE) {
        const auto payload = Span<const uint8_t>(queued.payload, queued.length);
        const esp_err_t err = send_datagram(queued.ip, payload);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "TX command -> %s payload=%s", queued.ip, format_poll_payload(payload).c_str());
        }
    }
}

// Steady-state poll matches Python gateway/udp_bus.py (IPBox cadence):
// input I0000 ~2 s; relay P0000 + dimmer I9900 ~20 s. These keepalives carry
// no channel state (replies P000000000 / I0154999).
// Wall buttons switch relays/dimmers peer-to-peer (input -> actuator, hub
// absent) and the actuator answers the input module, not the hub, so nothing
// unsolicited reaches the rx task. Channel state is re-read by the boot sweep
// and at runtime by run_state_refresh_step() (periodic + after button events).
void send_poll_due(TickType_t now)
{
    if (s_registry == nullptr) {
        return;
    }

    const bool input_due = static_cast<int32_t>(now - s_next_input_poll) >= 0;
    const bool actuator_due = static_cast<int32_t>(now - s_next_actuator_poll) >= 0;
    if (!input_due && !actuator_due) {
        return;
    }

    if (input_due) {
        s_next_input_poll = now + pdMS_TO_TICKS(kInputPollIntervalMs);
    }
    if (actuator_due) {
        s_next_actuator_poll = now + pdMS_TO_TICKS(kActuatorPollIntervalMs);
    }

    for (const auto &module : s_registry->active_modules()) {
        const bool poll_this = (module.type == registry::ModuleType::Input && input_due) ||
                               (module.type != registry::ModuleType::Input && actuator_due);
        if (!poll_this) {
            continue;
        }

        const auto payload = poll_payload_for_type(registry::module_type_to_string(module.type));
        if (payload.empty()) {
            continue;
        }
        const esp_err_t err = send_datagram(module.ip.c_str(), payload);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "TX poll -> %s (%s) payload=%s", module.ip.c_str(),
                     registry::module_type_to_string(module.type), format_poll_payload(payload).c_str());
        }
        drain_command_queue();
    }
}

// Fire-and-forget runtime status refresh, one paced query per call. rx_task
// owns the socket at runtime: replies (I000<CH><state>, I0154<ch><vv>) go
// through DeviceRegistry::handle_packet(), which updates state and notifies
// Matter listeners on change only. Never blocks poll_task; a sweep resumes
// across ticks. Returns ticks until the refresh needs attention again.
TickType_t run_state_refresh_step(TickType_t now)
{
    if (s_button_event_seen.exchange(false)) {
        s_refresh.notify_button_event(s_button_event_tick.load());
    }

    // Queued (Matter) commands go first; the refresh waits until they drained.
    if (s_command_queue != nullptr && uxQueueMessagesWaiting(s_command_queue) > 0) {
        return 1;
    }

    const RefreshTrigger trigger = s_refresh.maybe_start(now, s_refresh_queries.size());
    if (trigger != RefreshTrigger::None) {
        ESP_LOGI(TAG, "State refresh (%s): %u channel status read(s)", refresh_trigger_to_string(trigger),
                 static_cast<unsigned>(s_refresh_queries.size()));
    }

    const int index = s_refresh.next_query(now);
    if (index >= 0 && static_cast<size_t>(index) < s_refresh_queries.size()) {
        const auto &query = s_refresh_queries[static_cast<size_t>(index)];
        const auto payload = Span<const uint8_t>(query.payload.data(), query.payload.size());
        if (send_datagram(query.module_ip.c_str(), payload) == ESP_OK) {
            ESP_LOGD(TAG, "TX refresh -> %s ch%d payload=%s", query.module_ip.c_str(), query.channel,
                     format_poll_payload(payload).c_str());
        }
    }
    return s_refresh.ticks_until_due(now);
}

void poll_task(void *arg)
{
    (void)arg;
    // Commands drain as soon as send_raw_command() notifies this task; polls
    // tick at the faster of input/actuator intervals. Without the notify a
    // queued command sat until the next poll tick (field test 2026-07-12).
    TickType_t next_tick = xTaskGetTickCount();
    while (s_running) {
        drain_command_queue();

        TickType_t now = xTaskGetTickCount();
        if (static_cast<int32_t>(now - next_tick) >= 0) {
            send_poll_due(now);
            next_tick = now + pdMS_TO_TICKS(kPollTickMs);
        }

        now = xTaskGetTickCount();
        const TickType_t refresh_wait = run_state_refresh_step(now);

        TickType_t wait = static_cast<int32_t>(next_tick - now) > 0 ? next_tick - now : 1;
        wait = std::max<TickType_t>(1, std::min(wait, refresh_wait));
        ulTaskNotifyTake(pdTRUE, wait);
    }
    vTaskDelete(nullptr);
}

void rx_task(void *arg)
{
    (void)arg;
    std::vector<uint8_t> buffer(kMaxDatagram);

    while (s_running) {
        sockaddr_in source = {};
        socklen_t source_len = sizeof(source);
        const int received = recvfrom(s_socket, buffer.data(), buffer.size(), 0,
                                      reinterpret_cast<sockaddr *>(&source), &source_len);
        if (received < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            ESP_LOGW(TAG, "recvfrom failed: errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        char ip_str[INET_ADDRSTRLEN] = {};
        inet_ntoa_r(source.sin_addr, ip_str, sizeof(ip_str));
        const int src_port = ntohs(source.sin_port);
        const auto packet = Span<const uint8_t>(buffer.data(), static_cast<std::size_t>(received));

        ESP_LOGI(TAG, "RX reply <- %s:%d (%d bytes) data=%s", ip_str, src_port, received,
                 format_payload_preview(packet).c_str());

        if (s_registry != nullptr) {
            s_registry->handle_packet(ip_str, packet);
        }
    }
    vTaskDelete(nullptr);
}

// Probe the first configured relay until ARP/route to the field-bus VLAN is ready.
// Returns false if no reply within the timeout (boot sweep may still be attempted).
bool wait_for_field_bus_reachability(const registry::DeviceRegistry &registry)
{
    const char *probe_ip = nullptr;
    for (const auto &module : registry.active_modules()) {
        if (module.type == registry::ModuleType::Relay) {
            probe_ip = module.ip.c_str();
            break;
        }
    }
    if (probe_ip == nullptr) {
        return true;
    }

    const auto poll = poll_payload_for_type("relay");
    std::vector<uint8_t> buffer(kMaxDatagram);
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(kFieldBusReachabilityTimeoutMs);

    ESP_LOGI(TAG, "Waiting for field-bus reachability to %s", probe_ip);
    while (static_cast<int32_t>(deadline - xTaskGetTickCount()) > 0) {
        if (send_datagram(probe_ip, poll) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(kFieldBusProbeIntervalMs));
            continue;
        }

        sockaddr_in source = {};
        socklen_t source_len = sizeof(source);
        const int received = recvfrom(s_socket, buffer.data(), buffer.size(), 0,
                                      reinterpret_cast<sockaddr *>(&source), &source_len);
        if (received >= 0) {
            ESP_LOGI(TAG, "Field-bus reachable (%s replied, %d bytes)", probe_ip, received);
            drain_udp_rx_socket();
            return true;
        }

        vTaskDelay(pdMS_TO_TICKS(kFieldBusProbeIntervalMs));
    }

    ESP_LOGW(TAG, "Field-bus reachability probe timed out after %d ms", kFieldBusReachabilityTimeoutMs);
    return false;
}

// Sends one boot-sweep status query to a module channel and waits for the
// matching reply, retrying up to kBootSweepChannelRetries times. `on_packet`
// gets every datagram from the module and returns true once the reply for
// this channel has been seeded (a late reply for another channel of the same
// module may be seeded on the way — see run_boot_sweep). Datagrams from other
// hosts are drained. Sets *heard when any datagram from the module arrived,
// so the caller can tell an offline module from a slow channel.
// Returns true when the channel was seeded.
bool boot_sweep_channel(const std::string &module_ip, const char *kind, int channel,
                        const std::vector<uint8_t> &query,
                        const std::function<bool(Span<const uint8_t>)> &on_packet, bool *heard)
{
    std::vector<uint8_t> buffer(kMaxDatagram);

    for (int attempt = 0; attempt < kBootSweepChannelRetries; ++attempt) {
        if (attempt > 0) {
            vTaskDelay(pdMS_TO_TICKS(kFieldBusProbeIntervalMs));
        }

        if (send_datagram(module_ip.c_str(), Span<const uint8_t>(query.data(), query.size())) != ESP_OK) {
            continue;
        }

        const TickType_t recv_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(kFieldBusProbeIntervalMs);
        while (static_cast<int32_t>(recv_deadline - xTaskGetTickCount()) > 0) {
            sockaddr_in source = {};
            socklen_t source_len = sizeof(source);
            const int received = recvfrom(s_socket, buffer.data(), buffer.size(), 0,
                                          reinterpret_cast<sockaddr *>(&source), &source_len);
            if (received < 0) {
                break;
            }

            char ip_str[INET_ADDRSTRLEN] = {};
            inet_ntoa_r(source.sin_addr, ip_str, sizeof(ip_str));
            const auto packet = Span<const uint8_t>(buffer.data(), static_cast<std::size_t>(received));

            if (module_ip == ip_str) {
                *heard = true;
                if (on_packet(packet)) {
                    return true;
                }
            }
            ESP_LOGD(TAG, "Boot sweep %s %s ch%d: not the awaited reply from %s data=%s", kind, module_ip.c_str(),
                     channel, ip_str, format_payload_preview(packet).c_str());
        }
    }

    ESP_LOGW(TAG, "Boot sweep %s %s ch%d: no matching reply after %d attempts", kind, module_ip.c_str(), channel,
             kBootSweepChannelRetries);
    return false;
}

// Boot-time status sweep over every configured relay and dimmer channel.
// Runs synchronously before poll_task/rx_task exist, so nothing else reads
// the socket and there is no RX race. Seeds DeviceRegistry so Matter
// endpoints start in the true physical state instead of a hardcoded "off".
//
// Relay (native IPBox behaviour, RE evidence 2026-06-12):
//   I<CH>00 -> I000<CH><state>, one query per configured relay channel.
// Dimmer (IPBuilding 03.07 controle, RE evidence 2026-08-05):
//   I<ch>000000 -> I0154<ch><vv>, one query per configured dimmer channel.
//   Not the 5-byte I<CH>00 form — that does not select a channel on IP0300.
//   Same as Python gateway/state_poll.py sweep_dimmer_states().
//
// Robustness (lab test 2026-12-03):
// - Modules answer a status query for every channel number, even channels
//   that do not exist (reply "off"/0%). A module that sends nothing at all
//   while its first channel is swept is offline: its remaining channels are
//   skipped instead of costing ~2.5 s each.
// - A cold path can delay replies by seconds. A late reply for another
//   configured channel of the same module is seeded when it arrives instead
//   of being drained, and that channel is not queried again.
void run_boot_sweep(registry::DeviceRegistry &registry)
{
    int relay_total = 0;
    int relay_seeded = 0;
    int dimmer_total = 0;
    int dimmer_seeded = 0;

    for (const auto &module : registry.active_modules()) {
        if (module.type != registry::ModuleType::Relay && module.type != registry::ModuleType::Dimmer) {
            continue;
        }
        const bool is_relay = module.type == registry::ModuleType::Relay;
        const char *kind = is_relay ? "relay" : "dimmer";

        std::vector<int> configured;
        for (const auto &channel : module.channels) {
            if (!is_relay && payloads::encode_dimmer_status_poll(channel.ch).empty()) {
                ESP_LOGW(TAG, "Boot sweep dimmer %s: invalid channel %d — skipped", module.ip.c_str(), channel.ch);
                continue;
            }
            configured.push_back(channel.ch);
        }
        const auto is_configured = [&](int ch) {
            return std::find(configured.begin(), configured.end(), ch) != configured.end();
        };
        std::vector<int> seeded;
        const auto is_seeded = [&](int ch) { return std::find(seeded.begin(), seeded.end(), ch) != seeded.end(); };

        // Seeds whatever configured channel this datagram reports (once per
        // channel). Returns the reported channel, or -1 if it is no status reply.
        const auto seed_from_packet = [&](Span<const uint8_t> packet) -> int {
            if (is_relay) {
                const auto status = payloads::decode_relay_status(packet);
                if (!status) {
                    return -1;
                }
                if (is_configured(status->channel) && !is_seeded(status->channel)) {
                    registry.seed_relay_state(registry::DeviceKey{module.ip, module.type, status->channel},
                                              status->state, status->state_code);
                    seeded.push_back(status->channel);
                    ESP_LOGI(TAG, "Boot sweep relay %s ch%d -> %s", module.ip.c_str(), status->channel,
                             status->state.c_str());
                }
                return status->channel;
            }
            // decode_dimmer_status() already rejects the I0154999 idle heartbeat.
            const auto status = payloads::decode_dimmer_status(packet);
            if (!status) {
                return -1;
            }
            if (is_configured(status->channel) && !is_seeded(status->channel)) {
                registry.seed_dimmer_state(registry::DeviceKey{module.ip, module.type, status->channel},
                                           status->level_percent, status->internal_value_code);
                seeded.push_back(status->channel);
                ESP_LOGI(TAG, "Boot sweep dimmer %s ch%d -> %d%%", module.ip.c_str(), status->channel,
                         status->level_percent);
            }
            return status->channel;
        };

        bool heard_from_module = false;
        for (size_t i = 0; i < configured.size(); ++i) {
            const int ch = configured[i];
            if (is_seeded(ch)) {
                continue;  // already seeded by a late reply
            }
            const auto query = is_relay ? payloads::encode_relay_status_query(ch)
                                        : payloads::encode_dimmer_status_poll(ch);
            boot_sweep_channel(
                module.ip, kind, ch, query,
                [&](Span<const uint8_t> packet) {
                    seed_from_packet(packet);
                    return is_seeded(ch);
                },
                &heard_from_module);

            if (!heard_from_module) {
                const size_t remaining = configured.size() - i - 1;
                if (remaining > 0) {
                    ESP_LOGW(TAG, "Boot sweep %s %s: module sent nothing — skipping %u remaining channel(s)", kind,
                             module.ip.c_str(), static_cast<unsigned>(remaining));
                }
                break;
            }
        }

        if (seeded.size() < configured.size()) {
            std::string missing;
            for (int ch : configured) {
                if (!is_seeded(ch)) {
                    missing += (missing.empty() ? "" : ",") + std::to_string(ch);
                }
            }
            ESP_LOGW(TAG, "Boot sweep %s %s: no initial state for ch %s (stays off until first status event)", kind,
                     module.ip.c_str(), missing.c_str());
        }

        if (is_relay) {
            relay_total += static_cast<int>(configured.size());
            relay_seeded += static_cast<int>(seeded.size());
        } else {
            dimmer_total += static_cast<int>(configured.size());
            dimmer_seeded += static_cast<int>(seeded.size());
        }
    }

    if (relay_total > 0 || dimmer_total > 0) {
        ESP_LOGI(TAG, "Boot sweep complete: %d/%d relay, %d/%d dimmer channel(s) seeded", relay_seeded, relay_total,
                 dimmer_seeded, dimmer_total);
    }
}

}  // namespace

esp_err_t start(registry::DeviceRegistry &registry)
{
    if (s_running) {
        return ESP_OK;
    }

    s_registry = &registry;

    esp_netif_ip_info_t eth_ip = {};
    if (network::get_eth_ip_info(&eth_ip) != ESP_OK) {
        ESP_LOGE(TAG, "No ETH IP available (source=%s) — cannot bind veldbus socket", network::get_eth_ip_source());
        return ESP_ERR_INVALID_STATE;
    }
    const in_addr_t bind_addr = eth_ip.ip.addr;
    char eth_ip_str[16] = {};
    esp_ip4addr_ntoa(&eth_ip.ip, eth_ip_str, sizeof(eth_ip_str));

    s_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_socket < 0) {
        ESP_LOGE(TAG, "socket() failed: errno=%d", errno);
        return ESP_FAIL;
    }

    int reuse = 1;
    setsockopt(s_socket, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    timeval timeout = {};
    timeout.tv_sec = 0;
    timeout.tv_usec = 200000;
    setsockopt(s_socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    sockaddr_in local = {};
    local.sin_family = AF_INET;
    local.sin_port = htons(kHubPort);
    local.sin_addr.s_addr = bind_addr;

    if (bind(s_socket, reinterpret_cast<sockaddr *>(&local), sizeof(local)) != 0) {
        ESP_LOGE(TAG, "bind(%s:%d) failed: errno=%d", eth_ip_str, kHubPort, errno);
        close(s_socket);
        s_socket = -1;
        return ESP_FAIL;
    }

    s_command_queue = xQueueCreate(kCommandQueueDepth, sizeof(OutboundCommand));
    if (s_command_queue == nullptr) {
        close(s_socket);
        s_socket = -1;
        return ESP_ERR_NO_MEM;
    }

    // Synchronous, before poll_task/rx_task spawn: no other task consumes
    // the socket yet, so single-shot send/recv per channel is race-free.
    wait_for_field_bus_reachability(registry);
    run_boot_sweep(registry);
    drain_udp_rx_socket();

    s_next_input_poll = 0;
    s_next_actuator_poll = 0;
    s_refresh_queries = build_refresh_queries(registry.active_modules());
    s_refresh.reset(xTaskGetTickCount());
    s_button_event_seen = false;
    registry.set_button_event_listener([](const std::string &, const registry::ButtonEvent &) {
        // rx_task context: hand off to poll_task, which owns the scheduler.
        s_button_event_tick = xTaskGetTickCount();
        s_button_event_seen = true;
        if (s_poll_task != nullptr) {
            xTaskNotifyGive(s_poll_task);
        }
    });
    s_running = true;
    if (xTaskCreate(poll_task, "udp_bus_poll", 4096, nullptr, configMAX_PRIORITIES - 3, &s_poll_task) != pdPASS) {
        s_running = false;
        vQueueDelete(s_command_queue);
        s_command_queue = nullptr;
        close(s_socket);
        s_socket = -1;
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(rx_task, "udp_bus_rx", 4096, nullptr, configMAX_PRIORITIES - 3, &s_rx_task) != pdPASS) {
        s_running = false;
        vTaskDelete(s_poll_task);
        s_poll_task = nullptr;
        vQueueDelete(s_command_queue);
        s_command_queue = nullptr;
        close(s_socket);
        s_socket = -1;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "UdpBusManager started on %s:%d (source=%s)", eth_ip_str, kHubPort, network::get_eth_ip_source());
    ESP_LOGI(TAG, "State refresh: %u channel(s) every %d s and %d ms after a button event",
             static_cast<unsigned>(s_refresh_queries.size()), kStateRefreshIntervalMs / 1000, kStateRefreshAfterButtonMs);
    return ESP_OK;
}

void stop()
{
    if (!s_running) {
        return;
    }

    s_running = false;
    if (s_poll_task != nullptr) {
        vTaskDelay(pdMS_TO_TICKS(kPollTickMs + 100));
        s_poll_task = nullptr;
    }
    if (s_rx_task != nullptr) {
        vTaskDelay(pdMS_TO_TICKS(100));
        s_rx_task = nullptr;
    }
    if (s_command_queue != nullptr) {
        vQueueDelete(s_command_queue);
        s_command_queue = nullptr;
    }
    if (s_socket >= 0) {
        close(s_socket);
        s_socket = -1;
    }
    s_next_input_poll = 0;
    s_next_actuator_poll = 0;
    s_registry->set_button_event_listener(nullptr);
    s_refresh_queries.clear();
    s_registry = nullptr;
}

esp_err_t send_raw_command(const char *module_ip, Span<const uint8_t> payload)
{
    if (!s_running || s_command_queue == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (module_ip == nullptr || module_ip[0] == '\0' || payload.empty()) {
        return ESP_ERR_INVALID_ARG;
    }
    if (payload.size() > kMaxDatagram) {
        return ESP_ERR_INVALID_SIZE;
    }

    OutboundCommand queued = {};
    strncpy(queued.ip, module_ip, sizeof(queued.ip) - 1);
    queued.length = payload.size();
    memcpy(queued.payload, payload.data(), payload.size());

    if (xQueueSend(s_command_queue, &queued, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Command queue full for %s", module_ip);
        return ESP_ERR_NO_MEM;
    }

    if (s_poll_task != nullptr) {
        xTaskNotifyGive(s_poll_task);  // Drain immediately instead of at the next poll tick.
    }

    return ESP_OK;
}

esp_err_t send_relay_command(const char *module_ip, int channel, payloads::RelayAction action)
{
    const auto wire = payloads::encode_relay_command(payloads::RelayCommand{channel, action});
    return send_raw_command(module_ip, Span<const uint8_t>(wire.data(), wire.size()));
}

esp_err_t send_dimmer_command(const char *module_ip, int channel, int level_percent)
{
    const auto wire = payloads::encode_dim_command(payloads::DimmerCommand{channel, level_percent});
    return send_raw_command(module_ip, Span<const uint8_t>(wire.data(), wire.size()));
}

esp_err_t send_dimmer_off(const char *module_ip, int channel)
{
    const auto wire = payloads::encode_dim_off(channel);
    return send_raw_command(module_ip, Span<const uint8_t>(wire.data(), wire.size()));
}

esp_err_t send_dimmer_toggle(const char *module_ip, int channel)
{
    const auto wire = payloads::encode_dim_toggle(channel);
    return send_raw_command(module_ip, Span<const uint8_t>(wire.data(), wire.size()));
}

}  // namespace ipbuilding::veldbus
