// SPDX-License-Identifier: Apache-2.0
// Cooperative PAL, for targets without threads (Nano Lite on the ESP8266; on
// the host, the nano-coop preset). Periodic tasks are entries in a fixed
// table that run_due() runs when they are due; sleep_ns() runs them while it
// waits. Everything runs on one stack, so mutexes have nothing to do.
//
// The clocks, the random source and idle_ns() come from the target's port
// (core/src/coop/port_posix.cpp on the host).
#include "airoxr/pal.hpp"

#include <algorithm>
#include <array>

namespace airoxr::pal {

namespace {

constexpr std::int64_t kMaxWaitNs = 1000000000LL;  // 1 s

using TaskTable = std::array<PeriodicTask*, CONFIG_AIROXR_PAL_COOP_TASKS>;

TaskTable& tasks() noexcept {
    static TaskTable table{};
    return table;
}

}  // namespace

Mutex::Mutex() noexcept = default;

void Mutex::lock() noexcept {}

void Mutex::unlock() noexcept {}

bool PeriodicTask::start(const char* /*name*/, std::int64_t period_ns, TaskFn fn, void* ctx,
                         int /*rt_priority*/) noexcept {
    if (running_ || period_ns <= 0 || fn == nullptr) {
        return false;
    }
    for (PeriodicTask*& slot : tasks()) {
        if (slot == nullptr) {
            fn_ = fn;
            ctx_ = ctx;
            period_ns_ = period_ns;
            next_ns_ = monotonic_ns();  // first run at once, as a thread would
            active_ = false;
            running_ = true;
            slot = this;
            return true;
        }
    }
    return false;  // table full: raise CONFIG_AIROXR_PAL_COOP_TASKS
}

void PeriodicTask::stop() noexcept {
    if (!running_) {
        return;
    }
    for (PeriodicTask*& slot : tasks()) {
        if (slot == this) {
            slot = nullptr;
        }
    }
    running_ = false;
}

std::int64_t run_due() noexcept {
    std::int64_t wait = kMaxWaitNs;
    for (PeriodicTask* const& slot : tasks()) {
        PeriodicTask* task = slot;
        // A running task (for example one that called sleep_ns) is not
        // entered again, and does not count towards the wait.
        if (task == nullptr || task->active_) {
            continue;
        }
        std::int64_t now = monotonic_ns();
        if (now >= task->next_ns_) {
            task->active_ = true;
            task->fn_(task->ctx_);
            task->active_ = false;
            if (slot != task) {
                continue;  // stopped while it ran
            }
            now = monotonic_ns();
            // Overran: skip the missed periods (the next run starts at once).
            task->next_ns_ = std::max(task->next_ns_ + task->period_ns_, now);
        }
        wait = std::min(wait, task->next_ns_ - now);
    }
    return std::max<std::int64_t>(wait, 0);
}

void sleep_ns(std::int64_t ns) noexcept {
    if (ns <= 0) {
        return;
    }
    const std::int64_t until = monotonic_ns() + ns;
    for (;;) {
        const std::int64_t next = run_due();
        const std::int64_t now = monotonic_ns();
        if (now >= until) {
            return;
        }
        port::idle_ns(std::min(next, until - now));
    }
}

}  // namespace airoxr::pal
