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

RefreshScheduler::RefreshScheduler(uint32_t interval_ticks, uint32_t pacing_ticks)
    : interval_(interval_ticks), pacing_(pacing_ticks)
{
}

void RefreshScheduler::reset(uint32_t now)
{
    next_periodic_ = now + interval_;
    in_progress_ = false;
    index_ = 0;
    count_ = 0;
    next_send_ = now;
}

bool RefreshScheduler::maybe_start(uint32_t now, std::size_t query_count)
{
    if (in_progress_ || !reached(now, next_periodic_)) {
        return false;
    }
    next_periodic_ = now + interval_;
    if (query_count == 0) {
        return false;
    }
    in_progress_ = true;
    index_ = 0;
    count_ = query_count;
    next_send_ = now;
    return true;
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
    return in_progress_ ? remaining(now, next_send_) : remaining(now, next_periodic_);
}

}  // namespace ipbuilding::veldbus
