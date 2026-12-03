#pragma once

// Runtime relay/dimmer status refresh — port of Python gateway
// gateway/state_poll.py ActuatorStateRefresher (IPBuilding-Gateway PRs #54, #55).
//
// Why: input modules switch relays and dimmers peer-to-peer (input -> actuator,
// hub absent; dimmer path proven by capture 2026-06-22). The actuator answers
// the input module, not the hub, and the P0000/I9900 keepalives carry no channel
// state. Without re-reading channel state, Matter keeps the boot-time state until
// reboot (stale ch18/ch23 on the live install, 2026-12-03).
//
// Pure logic, no FreeRTOS/lwIP: times are plain tick counts so the scheduler is
// unit-testable on host (test/payload). udp_bus_manager drives it from poll_task.

#include "registry/types.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ipbuilding::veldbus {

struct RefreshQuery {
    std::string module_ip;
    registry::ModuleType type = registry::ModuleType::Relay;
    int channel = 0;
    std::vector<uint8_t> payload;
};

// One status query per configured relay channel (I<CH>00) and dimmer channel
// (I<ch>000000), relays first — same encoders as the boot sweep. Input modules
// and dimmer channels the encoder rejects are skipped.
std::vector<RefreshQuery> build_refresh_queries(const std::vector<registry::ModuleConfig> &modules);

enum class RefreshTrigger { None, Periodic, ButtonEvent };

const char *refresh_trigger_to_string(RefreshTrigger trigger);

// Schedules refresh sweeps and paces their queries. A sweep is a pass over N
// queries sent one per `pacing` ticks; it starts when the periodic deadline or
// the post-button deadline passes. Each button event pushes the post-button
// deadline (debounce). A button event during a sweep queues one follow-up
// sweep; sweeps never overlap. Tick arithmetic is wrap-safe.
class RefreshScheduler {
public:
    RefreshScheduler(uint32_t interval_ticks, uint32_t after_event_ticks, uint32_t pacing_ticks);

    // Arms the periodic deadline at now + interval and drops any pending sweep.
    void reset(uint32_t now);

    // A wall-button event (B-…E press/release) was seen at `now`.
    void notify_button_event(uint32_t now);

    // Starts a sweep over `query_count` queries if one is due and none runs.
    // Returns what triggered it, or None. A start re-arms the periodic deadline.
    RefreshTrigger maybe_start(uint32_t now, std::size_t query_count);

    // Index of the query to send now, or -1 when none is due (no sweep, or
    // pacing not elapsed). The caller sends it; the sweep ends after the last.
    int next_query(uint32_t now);

    bool in_progress() const { return in_progress_; }
    bool button_pending() const { return button_pending_; }

    // Ticks until the scheduler next needs attention (next paced query, next
    // sweep deadline). 0 when something is due now.
    uint32_t ticks_until_due(uint32_t now) const;

private:
    static bool reached(uint32_t now, uint32_t deadline) { return static_cast<int32_t>(now - deadline) >= 0; }
    static uint32_t remaining(uint32_t now, uint32_t deadline)
    {
        return reached(now, deadline) ? 0 : deadline - now;
    }

    uint32_t interval_;
    uint32_t after_event_;
    uint32_t pacing_;

    uint32_t next_periodic_ = 0;
    bool button_pending_ = false;
    uint32_t button_deadline_ = 0;

    bool in_progress_ = false;
    std::size_t index_ = 0;
    std::size_t count_ = 0;
    uint32_t next_send_ = 0;
};

}  // namespace ipbuilding::veldbus
