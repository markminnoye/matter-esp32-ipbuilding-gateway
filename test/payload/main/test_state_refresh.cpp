#include "unity.h"

#include "registry/types.h"
#include "veldbus/state_refresh.h"

#include <string>
#include <vector>

using ipbuilding::registry::ChannelConfig;
using ipbuilding::registry::ModuleConfig;
using ipbuilding::registry::ModuleType;
using ipbuilding::veldbus::build_refresh_queries;
using ipbuilding::veldbus::RefreshScheduler;

namespace {

constexpr uint32_t kInterval = 300000;
constexpr uint32_t kPacing = 90;

ModuleConfig module(const char *ip, ModuleType type, std::vector<int> channels)
{
    ModuleConfig config;
    config.ip = ip;
    config.type = type;
    for (int ch : channels) {
        ChannelConfig channel;
        channel.ch = ch;
        config.channels.push_back(channel);
    }
    return config;
}

std::string as_text(const std::vector<uint8_t> &payload)
{
    return std::string(payload.begin(), payload.end());
}

// Drains a running sweep at exact pacing; returns the number of queries sent.
int run_sweep(RefreshScheduler &scheduler, uint32_t &now)
{
    int sent = 0;
    while (scheduler.in_progress()) {
        if (scheduler.next_query(now) >= 0) {
            ++sent;
        }
        now += kPacing;
    }
    return sent;
}

}  // namespace

TEST_CASE("refresh queries: relays first, then dimmers, same encoders as boot sweep", "[state_refresh]")
{
    const std::vector<ModuleConfig> modules = {
        module("10.10.1.40", ModuleType::Dimmer, {1, 4}),
        module("10.10.1.50", ModuleType::Input, {}),
        module("10.10.1.30", ModuleType::Relay, {18, 23}),
    };
    const auto queries = build_refresh_queries(modules);
    TEST_ASSERT_EQUAL(4, queries.size());

    TEST_ASSERT_EQUAL_STRING("10.10.1.30", queries[0].module_ip.c_str());
    TEST_ASSERT_EQUAL(18, queries[0].channel);
    TEST_ASSERT_EQUAL_STRING("I1800", as_text(queries[0].payload).c_str());
    TEST_ASSERT_EQUAL_STRING("I2300", as_text(queries[1].payload).c_str());

    TEST_ASSERT_EQUAL_STRING("10.10.1.40", queries[2].module_ip.c_str());
    TEST_ASSERT_EQUAL(static_cast<int>(ModuleType::Dimmer), static_cast<int>(queries[2].type));
    TEST_ASSERT_EQUAL_STRING("I1000000", as_text(queries[2].payload).c_str());
    TEST_ASSERT_EQUAL_STRING("I4000000", as_text(queries[3].payload).c_str());
}

TEST_CASE("refresh queries skip inactive channels and invalid dimmer channels", "[state_refresh]")
{
    auto relay = module("10.10.1.30", ModuleType::Relay, {1, 2});
    relay.channels[1].active = false;
    const std::vector<ModuleConfig> modules = {
        relay,
        module("10.10.1.40", ModuleType::Dimmer, {0, 99}),
    };
    const auto queries = build_refresh_queries(modules);
    TEST_ASSERT_EQUAL(2, queries.size());
    TEST_ASSERT_EQUAL(1, queries[0].channel);  // relay ch2 inactive
    TEST_ASSERT_EQUAL(0, queries[1].channel);  // dimmer ch99 out of range (0..7)
}

TEST_CASE("refresh scheduler: periodic sweep every interval, paced", "[state_refresh]")
{
    RefreshScheduler scheduler(kInterval, kPacing);
    uint32_t now = 1000;
    scheduler.reset(now);

    TEST_ASSERT_FALSE(scheduler.maybe_start(now, 3));
    TEST_ASSERT_EQUAL(kInterval, scheduler.ticks_until_due(now));
    TEST_ASSERT_EQUAL(-1, scheduler.next_query(now));

    now += kInterval - 1;
    TEST_ASSERT_FALSE(scheduler.maybe_start(now, 3));
    now += 1;
    TEST_ASSERT_TRUE(scheduler.maybe_start(now, 3));

    TEST_ASSERT_EQUAL(0, scheduler.next_query(now));
    TEST_ASSERT_EQUAL(-1, scheduler.next_query(now + kPacing - 1));  // pacing not elapsed
    TEST_ASSERT_EQUAL(kPacing - 1, scheduler.ticks_until_due(now + 1));
    TEST_ASSERT_EQUAL(1, scheduler.next_query(now + kPacing));
    TEST_ASSERT_TRUE(scheduler.in_progress());
    TEST_ASSERT_EQUAL(2, scheduler.next_query(now + 2 * kPacing));
    TEST_ASSERT_FALSE(scheduler.in_progress());
    TEST_ASSERT_EQUAL(-1, scheduler.next_query(now + 3 * kPacing));

    // Next periodic sweep one interval after the previous start.
    TEST_ASSERT_EQUAL(kInterval - 3 * kPacing, scheduler.ticks_until_due(now + 3 * kPacing));
}

TEST_CASE("refresh scheduler: a sweep resumes across ticks and never overlaps", "[state_refresh]")
{
    RefreshScheduler scheduler(kInterval, kPacing);
    uint32_t now = 0;
    scheduler.reset(now);
    now = kInterval;
    TEST_ASSERT_TRUE(scheduler.maybe_start(now, 30));
    TEST_ASSERT_EQUAL(0, scheduler.next_query(now));

    // Still running one interval later (e.g. long command backlog): no restart.
    TEST_ASSERT_FALSE(scheduler.maybe_start(now + kInterval, 30));

    now += kPacing;
    TEST_ASSERT_EQUAL(29, run_sweep(scheduler, now));  // resumes where it was, index 1..29
}

TEST_CASE("refresh scheduler: no channels configured never starts a sweep", "[state_refresh]")
{
    RefreshScheduler scheduler(kInterval, kPacing);
    scheduler.reset(0);
    TEST_ASSERT_FALSE(scheduler.maybe_start(kInterval, 0));
    TEST_ASSERT_FALSE(scheduler.in_progress());
    TEST_ASSERT_EQUAL(-1, scheduler.next_query(kInterval));
}

TEST_CASE("refresh scheduler: tick counter wrap-around", "[state_refresh]")
{
    RefreshScheduler scheduler(kInterval, kPacing);
    uint32_t now = 0xFFFFFFFFu - 100;
    scheduler.reset(now);
    TEST_ASSERT_FALSE(scheduler.maybe_start(now + kInterval - 1, 1));
    now += kInterval;  // wraps
    TEST_ASSERT_TRUE(scheduler.maybe_start(now, 1));
}
