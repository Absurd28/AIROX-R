// SPDX-License-Identifier: Apache-2.0
// TaskWatchdog: notices when a task stops making progress.
//
// Each watched task gets a channel with a deadline and must feed() it more
// often than that. A monitor thread (pal::PeriodicTask) checks the channels.
// When one misses its deadline the watchdog trips it once: it writes an
// action log entry (action "health/watchdog", target = task name, reason
// "missed-deadline") and calls the trip callback. Feeding again re-arms it.
//
// The same portable code runs on Linux and Zephyr. On hardware, a hardware
// watchdog that the monitor feeds is the backstop if the monitor itself
// stalls; that comes with the first real board (docs/decisions/0004).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/action_log.hpp"
#include "airoxr/config.h"
#include "airoxr/pal.hpp"
#include "airoxr/result.hpp"

namespace airoxr {

enum class WatchdogError : std::uint8_t {
    kFull,         ///< All CONFIG_AIROXR_WATCHDOG_TASKS channels are in use.
    kBadDeadline,  ///< Deadline must be positive.
    kBadName,      ///< Name missing or longer than kActionNameMax.
};

const char* to_string(WatchdogError error) noexcept;

class TaskWatchdog {
  public:
    using TripFn = void (*)(const char* task, void* ctx) noexcept;
    static constexpr std::size_t kMaxTasks = CONFIG_AIROXR_WATCHDOG_TASKS;

    /// log (optional) must be safe to call from the monitor thread, e.g. a
    /// SyncedSink. node names this node in log entries. on_trip is optional.
    TaskWatchdog(const char* node, ActionSink* log, TripFn on_trip, void* ctx) noexcept;

    /// Watch a task that must feed at least every deadline_ns. The deadline
    /// starts now. Returns the channel to feed.
    Result<std::size_t, WatchdogError> add(const char* name, std::int64_t deadline_ns) noexcept;

    /// The task is alive. Cheap: callable from a control loop.
    void feed(std::size_t channel) noexcept;

    /// Start the monitor thread, checking every check_period_ns.
    bool start(std::int64_t check_period_ns) noexcept;
    void stop() noexcept;

    /// One check at monotonic time now_ns (the monitor calls this).
    void check(std::int64_t now_ns) noexcept;

    /// How many times the channel has tripped.
    [[nodiscard]] std::uint32_t trips(std::size_t channel) const noexcept;

  private:
    struct Channel {
        const char* name = nullptr;
        std::int64_t deadline_ns = 0;
        std::int64_t last_feed_ns = 0;
        std::uint32_t trips = 0;
        bool tripped = false;
        bool used = false;
    };
    static void monitor(void* self) noexcept;
    void log_trip(const char* name) noexcept;

    const char* node_;
    ActionSink* log_;
    TripFn on_trip_;
    void* ctx_;
    mutable pal::Mutex mutex_;
    std::array<Channel, kMaxTasks> channels_{};
    pal::PeriodicTask monitor_;
};

}  // namespace airoxr
