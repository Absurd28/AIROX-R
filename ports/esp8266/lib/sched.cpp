// SPDX-License-Identifier: Apache-2.0
#include "sched.hpp"

namespace airoxr::web {

bool Scheduler::add(const char* name, std::uint32_t period_ms, TaskFn fn, void* ctx) noexcept {
    if (count_ >= kMaxTasks || fn == nullptr) {
        return false;
    }
    Task& t = tasks_[count_++];
    t.stats.name = name;
    t.stats.period_ms = period_ms;
    t.fn = fn;
    t.ctx = ctx;
    return true;
}

std::size_t Scheduler::run_due(std::uint32_t now_ms) noexcept {
    std::size_t ran = 0;
    for (std::size_t i = 0; i < count_; ++i) {
        Task& t = tasks_[i];
        // Unsigned subtraction handles the 49-day millis() wrap.
        if (t.ran && t.stats.period_ms != 0 && now_ms - t.last_ms < t.stats.period_ms) {
            continue;
        }
        t.ran = true;
        t.last_ms = now_ms;
        const std::uint32_t t0 = micros_();
        t.fn(t.ctx);
        const std::uint32_t us = micros_() - t0;
        ++t.stats.runs;
        if (us > t.stats.max_us) {
            t.stats.max_us = us;
        }
        if (us > budget_us_) {
            ++t.stats.overruns;
            if (overrun_cb_ != nullptr) {
                overrun_cb_(t.stats.name, us);
            }
        }
        ++ran;
    }
    return ran;
}

}  // namespace airoxr::web
