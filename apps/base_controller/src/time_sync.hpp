// SPDX-License-Identifier: Apache-2.0
// Zephyr: set Core's wall clock, so signed tokens can be checked for expiry.
// Zephyr's clock otherwise starts at 0, and every token would be refused.
// Two sources: an SNTP server, or (for a node with no IP link) the first
// builtin_interfaces/Time sample on the bus.
#pragma once

#include "airoxr/transport.hpp"

namespace airoxr::base {

/// Key the bus time source publishes on (tests/integration/bus_time.py).
inline constexpr const char* kBusTimeKey = "airoxr/time";

/// Query CONFIG_AIROXR_BASE_SNTP_SERVER ("addr[:port]") and set the wall
/// clock. False (and the clock untouched) if none is set or none answers.
bool sync_wall_clock() noexcept;

/// Wait up to timeout_s for a builtin_interfaces/Time sample on kBusTimeKey
/// and set the wall clock from it. False (and the clock untouched) if none
/// arrives or the samples cannot be decoded.
bool sync_wall_clock_from_bus(Transport& transport, int timeout_s) noexcept;

}  // namespace airoxr::base
