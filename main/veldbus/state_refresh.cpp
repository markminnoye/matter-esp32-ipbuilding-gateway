#include "state_refresh.h"

#include "veldbus/payloads/dimmer.h"
#include "veldbus/payloads/relay.h"

namespace ipbuilding::veldbus {

std::vector<RefreshQuery> build_refresh_queries(const std::vector<registry::ModuleConfig> &modules)
{
    std::vector<RefreshQuery> queries;
    for (const auto type : {registry::ModuleType::Relay, registry::ModuleType::Dimmer}) {
        for (const auto &module : modules) {
            if (module.type != type) {
                continue;
            }
            for (const auto &channel : module.channels) {
                if (!channel.active) {
                    continue;
                }
                auto payload = type == registry::ModuleType::Relay ? payloads::encode_relay_status_query(channel.ch)
                                                                   : payloads::encode_dimmer_status_poll(channel.ch);
                if (payload.empty()) {
                    continue;
                }
                queries.push_back(RefreshQuery{module.ip, type, channel.ch, std::move(payload)});
            }
        }
    }
    return queries;
}

const char *refresh_trigger_to_string(RefreshTrigger trigger)
{
    switch (trigger) {
    case RefreshTrigger::Periodic:
        return "periodic";
    case RefreshTrigger::ButtonEvent:
        return "after button event";
    case RefreshTrigger::None:
    default:
        return "none";
    }
}

RefreshScheduler::RefreshScheduler(uint32_t interval_ticks, uint32_t after_event_ticks, uint32_t pacing_ticks)
    : interval_(interval_ticks), after_event_(after_event_ticks), pacing_(pacing_ticks)
{
}

void RefreshScheduler::reset(uint32_t now)
{
    next_periodic_ = now + interval_;
    button_pending_ = false;
    in_progress_ = false;
    index_ = 0;
    count_ = 0;
    next_send_ = now;
}

void RefreshScheduler::notify_button_event(uint32_t now)
{
    button_pending_ = true;
    button_deadline_ = now + after_event_;
}

RefreshTrigger RefreshScheduler::maybe_start(uint32_t now, std::size_t query_count)
{
    if (in_progress_) {
        return RefreshTrigger::None;
    }

    RefreshTrigger trigger = RefreshTrigger::None;
    if (button_pending_ && reached(now, button_deadline_)) {
        trigger = RefreshTrigger::ButtonEvent;
    } else if (reached(now, next_periodic_)) {
        trigger = RefreshTrigger::Periodic;
    }
    if (trigger == RefreshTrigger::None) {
        return trigger;
    }

    // Either trigger reads every channel, so it also satisfies the other one:
    // a button sweep re-arms the periodic deadline, a periodic sweep that
    // starts after the last event clears it. An event still in its debounce
    // window keeps its own deadline.
    next_periodic_ = now + interval_;
    if (button_pending_ && reached(now, button_deadline_)) {
        button_pending_ = false;
    }

    if (query_count == 0) {
        return RefreshTrigger::None;
    }
    in_progress_ = true;
    index_ = 0;
    count_ = query_count;
    // A follow-up sweep right after the previous one still keeps the pacing gap.
    if (reached(now, next_send_)) {
        next_send_ = now;
    }
    return trigger;
}

int RefreshScheduler::next_query(uint32_t now)
{
    if (!in_progress_ || !reached(now, next_send_)) {
        return -1;
    }
    const int index = static_cast<int>(index_++);
    next_send_ = now + pacing_;
    if (index_ >= count_) {
        in_progress_ = false;
    }
    return index;
}

uint32_t RefreshScheduler::ticks_until_due(uint32_t now) const
{
    if (in_progress_) {
        return remaining(now, next_send_);
    }
    uint32_t wait = remaining(now, next_periodic_);
    if (button_pending_) {
        const uint32_t button_wait = remaining(now, button_deadline_);
        if (button_wait < wait) {
            wait = button_wait;
        }
    }
    return wait;
}

}  // namespace ipbuilding::veldbus
