// SPDX-License-Identifier: Apache-2.0
// PAL for Linux (Edge, Server, Air, and host tests).
#include "airoxr/pal.hpp"

#include <pthread.h>
#include <sched.h>
#include <sys/random.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <ctime>

namespace airoxr::pal {

namespace {

constexpr std::int64_t kNsPerSecond = 1000000000LL;

std::int64_t read_clock(clockid_t id) noexcept {
    timespec ts{};
    clock_gettime(id, &ts);
    return (static_cast<std::int64_t>(ts.tv_sec) * kNsPerSecond) + ts.tv_nsec;
}

timespec to_timespec(std::int64_t ns) noexcept {
    timespec ts{};
    ts.tv_sec = static_cast<time_t>(ns / kNsPerSecond);
    ts.tv_nsec = static_cast<long>(ns % kNsPerSecond);
    return ts;
}

}  // namespace

std::int64_t monotonic_ns() noexcept {
    return read_clock(CLOCK_MONOTONIC);
}

std::int64_t wall_ns() noexcept {
    return read_clock(CLOCK_REALTIME);
}

bool set_wall_ns(std::int64_t /*now_ns*/) noexcept {
    return false;
}

void sleep_ns(std::int64_t ns) noexcept {
    if (ns <= 0) {
        return;
    }
    const timespec until = to_timespec(monotonic_ns() + ns);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr) == EINTR) {
    }
}

bool random_bytes(std::uint8_t* out, std::size_t len) noexcept {
    std::size_t done = 0;
    while (done < len) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        const ssize_t n = getrandom(out + done, len - done, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    return true;
}

Mutex::Mutex() noexcept = default;

void Mutex::lock() noexcept {
    mutex_.lock();
}

void Mutex::unlock() noexcept {
    mutex_.unlock();
}

bool PeriodicTask::start(const char* name, std::int64_t period_ns, TaskFn fn, void* ctx,
                         int rt_priority) noexcept {
    if (running_ || period_ns <= 0 || fn == nullptr) {
        return false;
    }
    fn_ = fn;
    ctx_ = ctx;
    period_ns_ = period_ns;
    stop_.store(false);
    thread_ = std::thread([this] { loop(); });
    running_ = true;

    const pthread_t handle = thread_.native_handle();
    if (name != nullptr) {
        std::array<char, 16> short_name{};  // Linux limit: 15 characters
        std::strncpy(short_name.data(), name, short_name.size() - 1);
        pthread_setname_np(handle, short_name.data());
    }
    if (rt_priority > 0) {
        sched_param param{};
        param.sched_priority = rt_priority;
        // Needs CAP_SYS_NICE or an rtprio limit; without it the task stays normal.
        (void)pthread_setschedparam(handle, SCHED_FIFO, &param);
    }
    return true;
}

void PeriodicTask::stop() noexcept {
    if (!running_) {
        return;
    }
    stop_.store(true);
    thread_.join();
    running_ = false;
}

void PeriodicTask::loop() noexcept {
    std::int64_t next = monotonic_ns();
    while (!stop_.load()) {
        fn_(ctx_);
        next += period_ns_;
        const std::int64_t now = monotonic_ns();
        // Overran: skip the missed periods rather than run them back to back.
        next = std::max(next, now);
        const timespec until = to_timespec(next);
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr) == EINTR) {
        }
    }
}

}  // namespace airoxr::pal
