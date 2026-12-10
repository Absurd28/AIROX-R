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

}  // namespace

AIROXR_TEST_MAIN(pal) {
    test_clocks_and_sleep();
    test_random_bytes();
    test_periodic_task();
    return airoxr::test::finish("test_pal");
}
