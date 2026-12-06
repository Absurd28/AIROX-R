// SPDX-License-Identifier: Apache-2.0
#include "airoxr/variant.hpp"

#include "airoxr/config.h"

namespace airoxr {

const char* variant_name() noexcept {
    return CONFIG_AIROXR_VARIANT_NAME;
}

bool deterministic() noexcept {
#ifdef CONFIG_AIROXR_DETERMINISTIC
    return true;
#else
    return false;
#endif
}

}  // namespace airoxr
