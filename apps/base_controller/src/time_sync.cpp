// SPDX-License-Identifier: Apache-2.0
// Zephyr: wall clock from SNTP or from the bus. See time_sync.hpp.
#include "time_sync.hpp"

#include <stdlib.h>  // before Zephyr: see airoxr/pal.hpp
#include <zephyr/kernel.h>
#ifdef CONFIG_SNTP
#include <zephyr/net/net_ip.h>
#include <zephyr/net/sntp.h>
#endif

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "airoxr/cdr.hpp"
#include "airoxr/pal.hpp"
#include "builtin_interfaces/msg/time.hpp"

namespace airoxr::base {

bool sync_wall_clock() noexcept {
#ifdef CONFIG_SNTP
    const char* server = CONFIG_AIROXR_BASE_SNTP_SERVER;
    if (server[0] == '\0') {
        std::printf("base_controller: no SNTP server; the wall clock is not set\n");
        return false;
    }
    struct net_sockaddr addr{};
    if (!net_ipaddr_parse(server, std::strlen(server), &addr)) {
        std::printf("base_controller: bad SNTP server address %s\n", server);
        return false;
    }
    for (int attempt = 1; attempt <= 10; ++attempt) {
        struct sntp_time ts{};
        const int rc = sntp_simple_addr(&addr, sizeof(struct net_sockaddr_in), 2000, &ts);
        if (rc == 0) {
            const std::int64_t frac_ns = static_cast<std::int64_t>(
                (static_cast<std::uint64_t>(ts.fraction) * 1'000'000'000ULL) >> 32);
            const std::int64_t now =
                static_cast<std::int64_t>(ts.seconds) * 1'000'000'000LL + frac_ns;
            (void)pal::set_wall_ns(now);
            std::printf("base_controller: wall clock set from %s\n", server);
            return true;
        }
        std::printf("base_controller: SNTP attempt %d failed (%d)\n", attempt, rc);
        k_sleep(K_SECONDS(1));
    }
    return false;
#else
    std::printf("base_controller: built without SNTP; the wall clock is not set\n");
    return false;
#endif
}

namespace {

// The first decoded sample, in ns since the epoch; 0 until one arrives. A
// spinlock, not std::atomic: the ESP32-S3 has no 64-bit atomics.
struct k_spinlock g_bus_lock;
std::int64_t g_bus_ns = 0;

std::int64_t bus_ns() noexcept {
    const k_spinlock_key_t key = k_spin_lock(&g_bus_lock);
    const std::int64_t ns = g_bus_ns;
    k_spin_unlock(&g_bus_lock, key);
    return ns;
}

void on_time(Span<const std::uint8_t> payload, Span<const std::uint8_t> /*attachment*/,
             void* /*ctx*/) noexcept {
    builtin_interfaces::msg::Time msg;
    if (!deserialize(payload.data(), payload.size(), msg)) {
        return;  // not a Time: ignore it rather than guess
    }
    if (msg.sec <= 0 || msg.nanosec >= 1'000'000'000U) {
        return;  // not a plausible wall-clock time
    }
    const std::int64_t ns = static_cast<std::int64_t>(msg.sec) * 1'000'000'000LL +
                            static_cast<std::int64_t>(msg.nanosec);
    const k_spinlock_key_t key = k_spin_lock(&g_bus_lock);
    if (g_bus_ns == 0) {
        g_bus_ns = ns;
    }
    k_spin_unlock(&g_bus_lock, key);
}

}  // namespace

bool sync_wall_clock_from_bus(Transport& transport, int timeout_s) noexcept {
    if (!transport.subscribe(kBusTimeKey, &on_time, nullptr)) {
        std::printf("base_controller: cannot subscribe to %s\n", kBusTimeKey);
        return false;
    }
    for (int i = 0; i < timeout_s * 10; ++i) {
        const std::int64_t ns = bus_ns();
        if (ns != 0) {
            (void)pal::set_wall_ns(ns);
            std::printf("base_controller: wall clock set from %s\n", kBusTimeKey);
            return true;
        }
        k_sleep(K_MSEC(100));
    }
    std::printf("base_controller: no time on %s; the wall clock is not set\n", kBusTimeKey);
    return false;
}

}  // namespace airoxr::base
