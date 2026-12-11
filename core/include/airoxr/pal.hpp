// SPDX-License-Identifier: Apache-2.0
// Platform layer (PAL): the few operating-system services Core needs. One
// implementation per kernel: core/src/linux/pal.cpp (Linux, also used for host
// tests) and core/src/zephyr/pal.cpp (Zephyr). Targets without threads (the
// ESP8266) use the cooperative PAL, core/src/coop/pal.cpp, plus a small port
// for their clocks and random source (core/src/coop/port_posix.cpp on the
// host). Nothing else in Core calls the kernel directly.
#pragma once

#include <cstddef>
#include <cstdint>

#include "airoxr/config.h"

#ifdef __ZEPHYR__
// <stdlib.h> before any Zephyr header: Zephyr's toolchain header defines
// __unused, and with the host's GCC 13 (native_sim on CI) a later <stdlib.h>,
// pulled in by <string> or <cstdlib>, failed to compile ("declaration does
// not declare anything"). Its include guard keeps it out after this.
#include <stdlib.h>  // NOLINT(modernize-deprecated-headers)
#include <zephyr/kernel.h>
#elif defined(CONFIG_AIROXR_PAL_COOPERATIVE)
// No threads: nothing to include.
#else
#include <atomic>
#include <mutex>
#include <thread>
#endif

namespace airoxr::pal {

/// Monotonic time in ns (never jumps; starts at an arbitrary point).
[[nodiscard]] std::int64_t monotonic_ns() noexcept;

/// Wall-clock time in ns since the Unix epoch. On Linux, the system clock. On
/// Zephyr there is no clock source yet: it is the monotonic time plus an
/// offset set by set_wall_ns(), and 0-based until something sets it.
[[nodiscard]] std::int64_t wall_ns() noexcept;

/// Set the wall clock (Zephyr; on Linux the system owns the clock and this
/// returns false).
bool set_wall_ns(std::int64_t now_ns) noexcept;

/// Sleep at least ns. In the cooperative PAL, due periodic tasks run while
/// it waits (except one that is running already, such as the caller).
void sleep_ns(std::int64_t ns) noexcept;

/// Fill out with cryptographically secure random bytes. False if the platform
/// has no secure source (then out is unspecified).
[[nodiscard]] bool random_bytes(std::uint8_t* out, std::size_t len) noexcept;

class Mutex {
  public:
    Mutex() noexcept;
    ~Mutex() = default;
    Mutex(const Mutex&) = delete;
    Mutex& operator=(const Mutex&) = delete;
    Mutex(Mutex&&) = delete;
    Mutex& operator=(Mutex&&) = delete;

    void lock() noexcept;
    void unlock() noexcept;

  private:
#ifdef __ZEPHYR__
    struct k_mutex mutex_{};
#elif !defined(CONFIG_AIROXR_PAL_COOPERATIVE)
    std::mutex mutex_;
#endif
};

/// Holds a Mutex for the enclosing scope.
class LockGuard {
  public:
    explicit LockGuard(Mutex& m) noexcept : m_(m) { m_.lock(); }
    ~LockGuard() { m_.unlock(); }
    LockGuard(const LockGuard&) = delete;
    LockGuard& operator=(const LockGuard&) = delete;
    LockGuard(LockGuard&&) = delete;
    LockGuard& operator=(LockGuard&&) = delete;

  private:
    Mutex& m_;
};

using TaskFn = void (*)(void* ctx) noexcept;

/// Runs fn(ctx) every period from a thread of its own (cooperative PAL: from
/// run_due()). Periods are measured from the start time, so they do not
/// drift; if a run overruns, the next one starts at once and missed periods
/// are skipped.
class PeriodicTask {
  public:
    PeriodicTask() noexcept = default;
    ~PeriodicTask() { stop(); }
    PeriodicTask(const PeriodicTask&) = delete;
    PeriodicTask& operator=(const PeriodicTask&) = delete;
    PeriodicTask(PeriodicTask&&) = delete;
    PeriodicTask& operator=(PeriodicTask&&) = delete;

    /// Start the thread. name is for debugging (it may be shortened).
    /// rt_priority > 0 asks for real-time scheduling (Linux SCHED_FIFO with
    /// that priority, when the process is allowed it; otherwise normal).
    /// False if already running, period_ns <= 0, fn is null, or the thread
    /// cannot be created.
    bool start(const char* name, std::int64_t period_ns, TaskFn fn, void* ctx,
               int rt_priority = 0) noexcept;

    /// Ask the thread to finish and wait for it. Safe to call when stopped.
    /// Must not be called from fn itself.
    void stop() noexcept;

    [[nodiscard]] bool running() const noexcept { return running_; }

  private:
    void loop() noexcept;

    TaskFn fn_ = nullptr;
    void* ctx_ = nullptr;
    std::int64_t period_ns_ = 0;
    bool running_ = false;
#ifdef __ZEPHYR__
    static void entry(void* self, void* unused1, void* unused2);
    struct k_thread thread_{};
    atomic_t stop_ = ATOMIC_INIT(0);
    K_KERNEL_STACK_MEMBER(stack_, CONFIG_AIROXR_PAL_TASK_STACK_SIZE);
#elif defined(CONFIG_AIROXR_PAL_COOPERATIVE)
    friend std::int64_t run_due() noexcept;
    std::int64_t next_ns_ = 0;
    bool active_ = false;  // fn_ is running (run_due never re-enters it)
#else
    std::thread thread_;
    std::atomic<bool> stop_{false};
#endif
};

#ifdef CONFIG_AIROXR_PAL_COOPERATIVE
/// Run every started task that is due, each at most once. Returns the time
/// in ns until the next task is due (at most 1 s; 1 s when none is started).
/// The application's main loop calls this as often as it can.
std::int64_t run_due() noexcept;

/// Provided by the port (the target's clocks and random source): wait about
/// ns without running tasks, letting the system do its own work.
namespace port {
void idle_ns(std::int64_t ns) noexcept;
}  // namespace port
#endif

}  // namespace airoxr::pal
