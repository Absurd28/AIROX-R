// SPDX-License-Identifier: Apache-2.0
// The cooperative PAL's port for the host (Linux): clocks, random bytes and
// idling. Used by the nano-coop preset to test the ESP8266's code path.
#include <sys/random.h>

#include <cerrno>
#include <ctime>

#include "airoxr/pal.hpp"

namespace airoxr::pal {

namespace {

constexpr std::int64_t kNsPerSecond = 1000000000LL;

std::int64_t read_clock(clockid_t id) noexcept {
    timespec ts{};
    clock_gettime(id, &ts);
    return (static_cast<std::int64_t>(ts.tv_sec) * kNsPerSecond) + ts.tv_nsec;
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

namespace port {

void idle_ns(std::int64_t ns) noexcept {
    if (ns <= 0) {
        return;
    }
    timespec ts{};
    ts.tv_sec = static_cast<time_t>(ns / kNsPerSecond);
    ts.tv_nsec = static_cast<long>(ns % kNsPerSecond);
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    }
}

}  // namespace port

}  // namespace airoxr::pal
