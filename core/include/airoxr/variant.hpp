// SPDX-License-Identifier: Apache-2.0
// Which AIROX-R variant this build is, from the Kconfig configuration.
#pragma once

namespace airoxr {

/// "nano", "edge", "server", "space" or "air".
const char* variant_name() noexcept;

/// True for variants that must not allocate after initialisation (Nano, Space).
bool deterministic() noexcept;

}  // namespace airoxr
