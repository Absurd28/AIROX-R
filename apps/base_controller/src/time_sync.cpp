// SPDX-License-Identifier: Apache-2.0
// Zephyr: wall clock from SNTP. See time_sync.hpp.
#include "time_sync.hpp"

#include <stdlib.h>  // before Zephyr: see airoxr/pal.hpp
#include <zephyr/kernel.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/sntp.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "airoxr/pal.hpp"

namespace airoxr::base {

bool sync_wall_clock() noexcept {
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
}

}  // namespace airoxr::base
