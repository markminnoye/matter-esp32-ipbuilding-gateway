#include "unity.h"

#include "span.h"
#include "veldbus/payloads/dimmer.h"
#include "veldbus/payloads/input.h"
#include "veldbus/payloads/relay.h"

#include <vector>

using ipbuilding::Span;
using ipbuilding::veldbus::payloads::DimmerCommand;
using ipbuilding::veldbus::payloads::InputEventType;
using ipbuilding::veldbus::payloads::RelayAction;
using ipbuilding::veldbus::payloads::RelayCommand;

static Span<const uint8_t> as_span(const std::vector<uint8_t> &data)
{
    return Span<const uint8_t>(data.data(), data.size());
}

static bool bytes_equal(const std::vector<uint8_t> &actual, std::initializer_list<uint8_t> expected)
{
    if (actual.size() != expected.size()) {
        return false;
    }
    size_t i = 0;
    for (uint8_t byte : expected) {
        if (actual[i++] != byte) {
            return false;
        }
    }
    return true;
}

TEST_CASE("relay status on", "[payloads]")
{
    const std::vector<uint8_t> payload = {'I', '0', '0', '1', '0', '0', '1', '0', '0'};
    const auto status = ipbuilding::veldbus::payloads::decode_relay_status(as_span(payload));
    TEST_ASSERT_TRUE(status.has_value());
    TEST_ASSERT_EQUAL(10, status->channel);
    TEST_ASSERT_EQUAL_STRING("on", status->state.c_str());
}

TEST_CASE("relay status off", "[payloads]")
{
    const std::vector<uint8_t> payload = {'I', '0', '0', '0', '0', '0', '0', '0', '0'};
    const auto status = ipbuilding::veldbus::payloads::decode_relay_status(as_span(payload));
    TEST_ASSERT_TRUE(status.has_value());
    TEST_ASSERT_EQUAL(0, status->channel);
    TEST_ASSERT_EQUAL_STRING("off", status->state.c_str());
}

TEST_CASE("relay module status on (10-char, field test 2026-07-12)", "[payloads]")
{
    const std::vector<uint8_t> payload = {'I', '0', '0', '0', '1', '6', '0', '1', '0', '0'};
    const auto status = ipbuilding::veldbus::payloads::decode_relay_status(as_span(payload));
    TEST_ASSERT_TRUE(status.has_value());
    TEST_ASSERT_EQUAL(16, status->channel);
    TEST_ASSERT_EQUAL_STRING("on", status->state.c_str());
}

TEST_CASE("relay module status off (10-char)", "[payloads]")
{
    const std::vector<uint8_t> payload = {'I', '0', '0', '0', '0', '3', '0', '0', '0', '0'};
    const auto status = ipbuilding::veldbus::payloads::decode_relay_status(as_span(payload));
    TEST_ASSERT_TRUE(status.has_value());
    TEST_ASSERT_EQUAL(3, status->channel);
    TEST_ASSERT_EQUAL_STRING("off", status->state.c_str());
}

TEST_CASE("relay strip j envelope", "[payloads]")
{
    const std::vector<uint8_t> wrapped = {'m', 'J', 'S', '0', '0', '0', '0'};
    const auto stripped = ipbuilding::veldbus::payloads::strip_j_envelope(as_span(wrapped));
    TEST_ASSERT_TRUE(bytes_equal(stripped, {'S', '0', '0', '0', '0'}));
}

TEST_CASE("relay encode on", "[payloads]")
{
    RelayCommand cmd{0, RelayAction::On};
    const auto wire = ipbuilding::veldbus::payloads::encode_relay_command(cmd);
    TEST_ASSERT_TRUE(bytes_equal(wire, {'S', '0', '0', '0', '0'}));
}

TEST_CASE("relay poll echo", "[payloads]")
{
    const std::vector<uint8_t> payload = {'P', '0', '0', '0', '0', '0', '0', '0', '0', '0'};
    TEST_ASSERT_TRUE(ipbuilding::veldbus::payloads::is_relay_poll_echo(as_span(payload)));
    TEST_ASSERT_FALSE(ipbuilding::veldbus::payloads::decode_relay_status(as_span(payload)).has_value());
}

TEST_CASE("dimmer status 30 percent", "[payloads]")
{
    const std::vector<uint8_t> payload = {'I', '0', '1', '5', '4', '0', '3', '0'};
    const auto status = ipbuilding::veldbus::payloads::decode_dimmer_status(as_span(payload));
    TEST_ASSERT_TRUE(status.has_value());
    TEST_ASSERT_EQUAL(0, status->channel);
    TEST_ASSERT_EQUAL(30, status->level_percent);
}

TEST_CASE("dimmer channel in code regression", "[payloads]")
{
    const std::vector<uint8_t> payload = {'I', '0', '1', '5', '4', '1', '3', '0'};
    const auto status = ipbuilding::veldbus::payloads::decode_dimmer_status(as_span(payload));
    TEST_ASSERT_TRUE(status.has_value());
    TEST_ASSERT_EQUAL(1, status->channel);
    TEST_ASSERT_EQUAL(30, status->level_percent);
}

TEST_CASE("dimmer idle heartbeat ignored", "[payloads]")
{
    const std::vector<uint8_t> payload = {'I', '0', '1', '5', '4', '9', '9', '9'};
    TEST_ASSERT_TRUE(ipbuilding::veldbus::payloads::is_dimmer_idle_poll(as_span(payload)));
    TEST_ASSERT_FALSE(ipbuilding::veldbus::payloads::decode_dimmer_status(as_span(payload)).has_value());
}

TEST_CASE("dimmer encode command", "[payloads]")
{
    // Default fade is instant (000), Python parity since #50.
    const auto wire = ipbuilding::veldbus::payloads::encode_dim_command(DimmerCommand{0, 30});
    TEST_ASSERT_TRUE(bytes_equal(wire, {'S', '0', '3', '0', '1', '0', '0', '0'}));
    const auto full = ipbuilding::veldbus::payloads::encode_dim_command(DimmerCommand{2, 100});
    TEST_ASSERT_TRUE(bytes_equal(full, {'S', '2', '9', '9', '1', '0', '0', '0'}));
}

TEST_CASE("dimmer encode command with fade", "[payloads]")
{
    const auto f30 = ipbuilding::veldbus::payloads::encode_dim_command(DimmerCommand{0, 30}, 30);
    TEST_ASSERT_TRUE(bytes_equal(f30, {'S', '0', '3', '0', '1', '0', '3', '0'}));
    const auto f255 = ipbuilding::veldbus::payloads::encode_dim_command(DimmerCommand{1, 50}, 255);
    TEST_ASSERT_TRUE(bytes_equal(f255, {'S', '1', '5', '0', '1', '2', '5', '5'}));
    const auto f7 = ipbuilding::veldbus::payloads::encode_dim_command(DimmerCommand{1, 50}, 7);
    TEST_ASSERT_TRUE(bytes_equal(f7, {'S', '1', '5', '0', '1', '0', '0', '7'}));
}

TEST_CASE("dimmer fade out of range is not encoded", "[payloads]")
{
    // The module wraps above 255 (300 behaved as 44); never put that on the wire.
    TEST_ASSERT_TRUE(ipbuilding::veldbus::payloads::encode_dim_command(DimmerCommand{0, 30}, 256).empty());
    TEST_ASSERT_TRUE(ipbuilding::veldbus::payloads::encode_dim_command(DimmerCommand{0, 30}, -1).empty());
    TEST_ASSERT_TRUE(ipbuilding::veldbus::payloads::encode_dim_off(0, 300).empty());
    TEST_ASSERT_TRUE(ipbuilding::veldbus::payloads::is_valid_dimmer_fade(0));
    TEST_ASSERT_TRUE(ipbuilding::veldbus::payloads::is_valid_dimmer_fade(255));
    TEST_ASSERT_FALSE(ipbuilding::veldbus::payloads::is_valid_dimmer_fade(256));
}

TEST_CASE("dimmer encode off", "[payloads]")
{
    const auto ch0 = ipbuilding::veldbus::payloads::encode_dim_off(0);
    TEST_ASSERT_TRUE(bytes_equal(ch0, {'C', '0', '0', '0', '1', '0', '0', '0'}));
    const auto ch1 = ipbuilding::veldbus::payloads::encode_dim_off(1);
    TEST_ASSERT_TRUE(bytes_equal(ch1, {'C', '1', '0', '0', '1', '0', '0', '0'}));
    const auto ch1_fade = ipbuilding::veldbus::payloads::encode_dim_off(1, 30);
    TEST_ASSERT_TRUE(bytes_equal(ch1_fade, {'C', '1', '0', '0', '1', '0', '3', '0'}));
}

TEST_CASE("dimmer encode status poll", "[payloads]")
{
    const auto ch0 = ipbuilding::veldbus::payloads::encode_dimmer_status_poll(0);
    TEST_ASSERT_TRUE(bytes_equal(ch0, {'I', '0', '0', '0', '0', '0', '0', '0'}));
    const auto ch7 = ipbuilding::veldbus::payloads::encode_dimmer_status_poll(7);
    TEST_ASSERT_TRUE(bytes_equal(ch7, {'I', '7', '0', '0', '0', '0', '0', '0'}));
    TEST_ASSERT_TRUE(ipbuilding::veldbus::payloads::encode_dimmer_status_poll(8).empty());
    TEST_ASSERT_TRUE(ipbuilding::veldbus::payloads::encode_dimmer_status_poll(-1).empty());
}

TEST_CASE("dimmer status poll reply decodes per channel", "[payloads]")
{
    // Live lab replies 2026-08-05: I2000000 -> I0154299 (ch2 100%), I0000000 -> I0154000 (ch0 off).
    const std::vector<uint8_t> ch2_full = {'I', '0', '1', '5', '4', '2', '9', '9'};
    const auto full = ipbuilding::veldbus::payloads::decode_dimmer_status(as_span(ch2_full));
    TEST_ASSERT_TRUE(full.has_value());
    TEST_ASSERT_EQUAL(2, full->channel);
    TEST_ASSERT_EQUAL(100, full->level_percent);

    const std::vector<uint8_t> ch0_off = {'I', '0', '1', '5', '4', '0', '0', '0'};
    const auto off = ipbuilding::veldbus::payloads::decode_dimmer_status(as_span(ch0_off));
    TEST_ASSERT_TRUE(off.has_value());
    TEST_ASSERT_EQUAL(0, off->channel);
    TEST_ASSERT_EQUAL(0, off->level_percent);
}

TEST_CASE("dimmer encode toggle", "[payloads]")
{
    const auto ch0 = ipbuilding::veldbus::payloads::encode_dim_toggle(0);
    TEST_ASSERT_TRUE(bytes_equal(ch0, {'T', '0', '9', '9', '1', '0', '0', '0'}));
    const auto ch1 = ipbuilding::veldbus::payloads::encode_dim_toggle(1);
    TEST_ASSERT_TRUE(bytes_equal(ch1, {'T', '1', '9', '9', '1', '0', '0', '0'}));
}

TEST_CASE("input button press", "[payloads]")
{
    const std::vector<uint8_t> raw = {0x42, 0x2d, 0x2f, 0x81, 0x85, 0x19, 0x00, 0x00, 0xdf, 0x03, 0x01, 0x00, 0x45};
    const auto event = ipbuilding::veldbus::payloads::decode_input_event(as_span(raw));
    TEST_ASSERT_TRUE(event.has_value());
    TEST_ASSERT_EQUAL(static_cast<int>(InputEventType::Press), static_cast<int>(event->type));
    TEST_ASSERT_EQUAL_STRING("2f8185190000df", event->id_hex.c_str());
}

TEST_CASE("input poll idle reply", "[payloads]")
{
    const std::vector<uint8_t> raw = {0x49, 0x02, 0x52, 0x05, 0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x45};
    const auto event = ipbuilding::veldbus::payloads::decode_input_event(as_span(raw));
    TEST_ASSERT_TRUE(event.has_value());
    TEST_ASSERT_EQUAL(static_cast<int>(InputEventType::IdleStatus), static_cast<int>(event->type));
    TEST_ASSERT_EQUAL_STRING("050204", event->status_bytes_hex.c_str());
}

extern "C" void app_main(void)
{
    unity_run_menu();
}
