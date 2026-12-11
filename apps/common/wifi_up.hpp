// SPDX-License-Identifier: Apache-2.0
// Zephyr with Wi-Fi (a real ESP32-S3): join the network stored by Zephyr's
// Wi-Fi credentials library and get an address by DHCP, before the router is
// reached. The network is given at build time, never in this repository:
//   -DCONFIG_WIFI_CREDENTIALS_STATIC_SSID=\"...\"
//   -DCONFIG_WIFI_CREDENTIALS_STATIC_PASSWORD=\"...\"
#pragma once

namespace airoxr::apps {

/// Connect to the stored network and wait up to timeout_s for an IPv4
/// address. False if there is no Wi-Fi interface, the request fails, or no
/// address arrives in time.
bool wifi_up(int timeout_s) noexcept;

}  // namespace airoxr::apps
