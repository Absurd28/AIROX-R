// SPDX-License-Identifier: Apache-2.0
// Zephyr: set Core's wall clock from an SNTP server, so signed tokens can be
// checked for expiry. Zephyr's clock otherwise starts at 0, and every token
// would be refused.
#pragma once

namespace airoxr::base {

/// Query CONFIG_AIROXR_BASE_SNTP_SERVER ("addr[:port]") and set the wall
/// clock. False (and the clock untouched) if none is set or none answers.
bool sync_wall_clock() noexcept;

}  // namespace airoxr::base
