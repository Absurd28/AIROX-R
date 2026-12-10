// SPDX-License-Identifier: Apache-2.0
// TaskWatchdog: a starved task trips (once, logged); a fed task never does.
#include <array>
#include <cstring>

#include "airoxr/synced_sink.hpp"
#include "airoxr/watchdog.hpp"
#include "check.hpp"

namespace {

namespace pal = airoxr::pal;
using airoxr::TaskWatchdog;
using airoxr::WatchdogError;
constexpr std::int64_t kMs = 1000000LL;

struct Trips {
    pal::Mutex mutex;
    int count = 0;
    std::int64_t first_ns = 0;
    std::array<char, 16> last{};
};

void on_trip(const char* task, void* ctx) noexcept {
    auto* t = static_cast<Trips*>(ctx);
    const pal::LockGuard lock(t->mutex);
    if (t->count == 0) {
        t->first_ns = pal::monotonic_ns();
    }
    ++t->count;
    std::strncpy(t->last.data(), task, t->last.size() - 1);
}

struct Feeder {
    TaskWatchdog* wd = nullptr;
    std::size_t channel = 0;
};

void feed_it(void* ctx) noexcept {
    auto* f = static_cast<Feeder*>(ctx);
    f->wd->feed(f->channel);
}

template <typename S>
bool text_is(const S& s, const char* text) {
    return s.size() == std::strlen(text) && std::memcmp(s.data(), text, s.size()) == 0;
}

// Static: PeriodicTasks hold their stacks on Zephyr, and logs are large.
airoxr::ActionLog<8> g_log;
airoxr::SyncedSink g_sink(g_log);
Trips g_trips;
TaskWatchdog g_wd("test_node", &g_sink, on_trip, &g_trips);
pal::PeriodicTask g_feeder_task;
Feeder g_feeder;

void test_starved_trips_fed_does_not() {
    constexpr std::int64_t kDeadline = 200 * kMs;
    const auto fed = g_wd.add("fed", kDeadline);
    const std::int64_t added = pal::monotonic_ns();
    const auto starved = g_wd.add("starved", kDeadline);
    CHECK(fed.has_value() && starved.has_value());

    g_feeder.wd = &g_wd;
    g_feeder.channel = fed.value();
    CHECK(g_feeder_task.start("feeder", 10 * kMs, feed_it, &g_feeder));
    CHECK(g_wd.start(10 * kMs));

    pal::sleep_ns(1000 * kMs);

    CHECK(g_wd.trips(fed.value()) == 0);
    CHECK(g_wd.trips(starved.value()) == 1);  // once, not once per check
    {
        const pal::LockGuard lock(g_trips.mutex);
        CHECK(g_trips.count == 1);
        CHECK_STREQ(g_trips.last.data(), "starved");
        // Tripped after the deadline, and within a few checks of it.
        CHECK(g_trips.first_ns - added > kDeadline);
        CHECK(g_trips.first_ns - added < kDeadline + 150 * kMs);
    }

    // Feeding re-arms it; starving it again trips it again.
    g_wd.feed(starved.value());
    pal::sleep_ns(400 * kMs);
    CHECK(g_wd.trips(starved.value()) == 2);
    CHECK(g_wd.trips(fed.value()) == 0);

    g_wd.stop();
    g_feeder_task.stop();

    // Each trip is in the action log, and the log verifies.
    CHECK(g_log.size() == 2);
    for (std::size_t i = 0; i < g_log.size(); ++i) {
        CHECK(text_is(g_log.at(i).action, "health/watchdog"));
        CHECK(text_is(g_log.at(i).target, "starved"));
        CHECK(text_is(g_log.at(i).reason, "missed-deadline"));
        CHECK(text_is(g_log.at(i).node, "test_node"));
    }
    CHECK(g_log.verify().has_value());
}

void test_check_without_monitor() {
    TaskWatchdog wd("n", nullptr, nullptr, nullptr);
    const auto ch = wd.add("t", 100 * kMs);
    CHECK(ch.has_value());
    const std::int64_t now = pal::monotonic_ns();
    wd.check(now);
    CHECK(wd.trips(ch.value()) == 0);
    wd.check(now + 200 * kMs);
    CHECK(wd.trips(ch.value()) == 1);
    wd.check(now + 300 * kMs);
    CHECK(wd.trips(ch.value()) == 1);
    CHECK(wd.trips(999) == 0);
    wd.feed(999);  // ignored
}

void test_add_errors() {
    TaskWatchdog wd("n", nullptr, nullptr, nullptr);
    const auto no_name = wd.add(nullptr, kMs);
    CHECK(!no_name.has_value() && no_name.error() == WatchdogError::kBadName);
    const auto empty = wd.add("", kMs);
    CHECK(!empty.has_value() && empty.error() == WatchdogError::kBadName);
    const auto zero = wd.add("t", 0);
    CHECK(!zero.has_value() && zero.error() == WatchdogError::kBadDeadline);
    for (std::size_t i = 0; i < TaskWatchdog::kMaxTasks; ++i) {
        CHECK(wd.add("t", kMs).has_value());
    }
    const auto full = wd.add("t", kMs);
    CHECK(!full.has_value() && full.error() == WatchdogError::kFull);
    CHECK_STREQ(airoxr::to_string(WatchdogError::kFull), "full");
}

}  // namespace

AIROXR_TEST_MAIN(watchdog) {
    test_starved_trips_fed_does_not();
    test_check_without_monitor();
    test_add_errors();
    return airoxr::test::finish("test_watchdog");
}
