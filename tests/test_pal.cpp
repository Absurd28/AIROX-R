// SPDX-License-Identifier: Apache-2.0
// PAL: clocks, sleep, random bytes, mutex and periodic tasks, on Linux and Zephyr.
#include <array>

#include "airoxr/pal.hpp"
#include "check.hpp"

namespace {

namespace pal = airoxr::pal;
constexpr std::int64_t kMs = 1000000LL;

void test_clocks_and_sleep() {
    const std::int64_t t0 = pal::monotonic_ns();
    pal::sleep_ns(20 * kMs);
    const std::int64_t slept = pal::monotonic_ns() - t0;
    CHECK(slept >= 20 * kMs);
    CHECK(slept < 520 * kMs);  // generous: shared CI machines stall

#ifdef __ZEPHYR__
    // No clock source yet: the wall clock is whatever was last set.
    constexpr std::int64_t kSet = 1800000000LL * 1000000000LL;
    CHECK(pal::set_wall_ns(kSet));
    const std::int64_t wall = pal::wall_ns();
    CHECK(wall >= kSet && wall < kSet + 1000 * kMs);
#else
    // The system's clock, after 2025-01-01; Linux does not let us set it.
    CHECK(pal::wall_ns() > 1735689600LL * 1000000000LL);
    CHECK(!pal::set_wall_ns(0));
#endif
}

void test_random_bytes() {
    std::array<std::uint8_t, 32> a{};
    std::array<std::uint8_t, 32> b{};
    CHECK(pal::random_bytes(a.data(), a.size()));
    CHECK(pal::random_bytes(b.data(), b.size()));
    CHECK(a != b);
    CHECK((a != std::array<std::uint8_t, 32>{}));
    CHECK(pal::random_bytes(a.data(), 0));
}

struct Counter {
    pal::Mutex mutex;
    int runs = 0;
    std::int64_t first_ns = 0;
    std::int64_t last_ns = 0;
};

void count_run(void* ctx) noexcept {
    auto* c = static_cast<Counter*>(ctx);
    const pal::LockGuard lock(c->mutex);
    const std::int64_t now = pal::monotonic_ns();
    if (c->runs == 0) {
        c->first_ns = now;
    }
    c->last_ns = now;
    ++c->runs;
}

// Static: on Zephyr a PeriodicTask holds its thread's stack.
pal::PeriodicTask g_task;
Counter g_counter;

void test_periodic_task() {
    CHECK(!g_task.running());
    CHECK(!g_task.start("bad", 0, count_run, &g_counter));
    CHECK(!g_task.start("bad", 10 * kMs, nullptr, &g_counter));

    CHECK(g_task.start("counter", 10 * kMs, count_run, &g_counter));
    CHECK(g_task.running());
    CHECK(!g_task.start("again", 10 * kMs, count_run, &g_counter));
    pal::sleep_ns(205 * kMs);
    g_task.stop();
    CHECK(!g_task.running());

    int runs = 0;
    std::int64_t span = 0;
    {
        const pal::LockGuard lock(g_counter.mutex);
        runs = g_counter.runs;
        span = g_counter.last_ns - g_counter.first_ns;
    }
    // About 21 runs in 205 ms; allow for a slow start and scheduling noise.
    CHECK(runs >= 10 && runs <= 25);
    // Periods do not drift: (runs - 1) periods take about (runs - 1) * 10 ms.
    CHECK(span >= (runs - 1) * 10 * kMs - 5 * kMs);

    // Stopped means stopped.
    pal::sleep_ns(50 * kMs);
    {
        const pal::LockGuard lock(g_counter.mutex);
        CHECK(g_counter.runs == runs);
    }
    g_task.stop();  // harmless when stopped
}

#ifdef CONFIG_AIROXR_PAL_COOPERATIVE
// The cooperative PAL: tasks run only from run_due() (or sleep_ns()), never
// re-enter themselves, and skip missed periods instead of catching up.
struct Slow {
    int runs = 0;
    int others_seen = 0;  // runs of g_fast seen while this task slept
};
Counter g_fast_counter;
pal::PeriodicTask g_slow_task;
pal::PeriodicTask g_fast_task;
Slow g_slow;

void slow_run(void* ctx) noexcept {
    auto* s = static_cast<Slow*>(ctx);
    ++s->runs;
    const int before = g_fast_counter.runs;
    pal::sleep_ns(35 * kMs);  // overruns its 10 ms period
    s->others_seen += g_fast_counter.runs - before;
}

void test_cooperative() {
    // Nothing runs until something calls run_due().
    Counter idle;
    pal::PeriodicTask t;
    CHECK(t.start("idle", 10 * kMs, count_run, &idle));
    const std::int64_t t0 = pal::monotonic_ns();
    while (pal::monotonic_ns() - t0 < 30 * kMs) {
    }
    CHECK(idle.runs == 0);
    // Late by three periods: it runs, and (as with threads) the next run
    // starts at once instead of making up the missed ones.
    CHECK(pal::run_due() == 0);
    CHECK(idle.runs == 1);
    (void)pal::run_due();
    CHECK(idle.runs == 2);
    CHECK(pal::run_due() > 0);  // back on schedule: the next is a period away
    CHECK(idle.runs == 2);
    t.stop();
    pal::sleep_ns(30 * kMs);
    CHECK(idle.runs == 2);  // stopped tasks never run

    // A task that sleeps lets others run, but is not entered again itself.
    CHECK(g_slow_task.start("slow", 10 * kMs, slow_run, &g_slow));
    CHECK(g_fast_task.start("fast", 5 * kMs, count_run, &g_fast_counter));
    pal::sleep_ns(200 * kMs);
    g_slow_task.stop();
    g_fast_task.stop();
    // 200 ms of 35 ms runs, back to back: about 6, never the 20 a 10 ms
    // period would give if missed periods were made up.
    CHECK(g_slow.runs >= 3 && g_slow.runs <= 7);
    CHECK(g_slow.others_seen >= 3 * g_slow.runs);
    CHECK(g_fast_counter.runs >= 25);

    // The table has room for CONFIG_AIROXR_PAL_COOP_TASKS tasks.
    std::array<pal::PeriodicTask, CONFIG_AIROXR_PAL_COOP_TASKS + 1> many;
    std::array<Counter, CONFIG_AIROXR_PAL_COOP_TASKS + 1> counters;
    for (std::size_t i = 0; i < CONFIG_AIROXR_PAL_COOP_TASKS; ++i) {
        CHECK(many.at(i).start("many", 10 * kMs, count_run, &counters.at(i)));
    }
    CHECK(!many.back().start("one-too-many", 10 * kMs, count_run, &counters.back()));
    for (auto& task : many) {
        task.stop();
    }
}
#endif

}  // namespace

AIROXR_TEST_MAIN(pal) {
    test_clocks_and_sleep();
    test_random_bytes();
    test_periodic_task();
#ifdef CONFIG_AIROXR_PAL_COOPERATIVE
    test_cooperative();
#endif
    return airoxr::test::finish("test_pal");
}
