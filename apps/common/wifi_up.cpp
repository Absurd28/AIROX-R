// SPDX-License-Identifier: Apache-2.0
// See wifi_up.hpp.
#include "wifi_up.hpp"

#include <stdlib.h>  // before Zephyr: see airoxr/pal.hpp
#include <zephyr/kernel.h>
#include <zephyr/net/dhcpv4.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/wifi_mgmt.h>

#include <cstdio>

namespace airoxr::apps {

bool wifi_up(int timeout_s) noexcept {
    struct net_if* iface = net_if_get_wifi_sta();
    if (iface == nullptr) {
        iface = net_if_get_first_wifi();
    }
    if (iface == nullptr) {
        std::printf("wifi: no Wi-Fi interface\n");
        return false;
    }
    if (net_mgmt(NET_REQUEST_WIFI_CONNECT_STORED, iface, nullptr, 0) != 0) {
        std::printf("wifi: cannot connect to the stored network\n");
        return false;
    }
    net_dhcpv4_start(iface);
    for (int i = 0; i < timeout_s * 10; ++i) {
        if (net_if_ipv4_get_global_addr(iface, NET_ADDR_PREFERRED) != nullptr) {
            std::printf("wifi: connected, address assigned\n");
            return true;
        }
        k_msleep(100);
    }
    std::printf("wifi: no address after %d s\n", timeout_s);
    return false;
}

}  // namespace airoxr::apps
