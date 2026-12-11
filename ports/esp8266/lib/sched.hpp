// SPDX-License-Identifier: Apache-2.0
// A cooperative scheduler for the ESP8266's single main loop. Each task runs
// to completion; the scheduler records how often and how long each one ran
// and counts budget overruns (a task that holds the loop starves Wi-Fi).
// Time comes from the caller, so tests drive it with a fake clock.
#pragma once

#include <cstddef>
#include <cstdint>

namespace airoxr::web {

using TaskFn = void (*)(void* ctx);
using MicrosFn = std::uint32_t (*)();

struct TaskStats {
    const char* name = "";
    std::uint32_t period_ms = 0;  ///< 0: run on every loop pass
    std::uint32_t runs = 0;
    std::uint32_t max_us = 0;
    std::uint32_t overruns = 0;  ///< runs longer than the budget
};

class Scheduler {
  public:
    static constexpr std::size_t kMaxTasks = 12;

    Scheduler(MicrosFn micros, std::uint32_t budget_us) noexcept
        : micros_(micros), budget_us_(budget_us) {}

    /// Returns false when the table is full.
    bool add(const char* name, std::uint32_t period_ms, TaskFn fn, void* ctx) noexcept;

    /// Run every task that is due at now_ms. Returns how many ran. A task
    /// over budget calls on_overrun (if set) with its name and duration.
    std::size_t run_due(std::uint32_t now_ms) noexcept;

    void on_overrun(void (*cb)(const char* name, std::uint32_t us)) noexcept { overrun_cb_ = cb; }

    [[nodiscard]] std::size_t size() const noexcept { return count_; }
    [[nodiscard]] const TaskStats& stats(std::size_t i) const noexcept { return tasks_[i].stats; }

  private:
    struct Task {
        TaskStats stats;
        TaskFn fn = nullptr;
        void* ctx = nullptr;
        std::uint32_t last_ms = 0;
        bool ran = false;
    };
    Task tasks_[kMaxTasks];
    std::size_t count_ = 0;
    MicrosFn micros_;
    std::uint32_t budget_us_;
    void (*overrun_cb_)(const char*, std::uint32_t) = nullptr;
};

}  // namespace airoxr::web
