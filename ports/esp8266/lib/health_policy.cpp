// SPDX-License-Identifier: Apache-2.0
#include "health_policy.hpp"

namespace airoxr::web {

bool HeapPolicy::sample(std::uint32_t now_ms, std::uint32_t max_free_block) noexcept {
    if (max_free_block >= min_block_) {
        low_ = false;
        return false;
    }
    if (!low_) {
        low_ = true;
        low_since_ = now_ms;
        return false;
    }
    return now_ms - low_since_ >= hold_ms_;
}

std::uint32_t Backoff::next(std::uint32_t random) noexcept {
    std::uint32_t delay = first_ms_;
    for (std::uint32_t i = 0; i < attempt_ && delay < max_ms_; ++i) {
        delay *= 2U;
    }
    if (delay > max_ms_) {
        delay = max_ms_;
    }
    if (attempt_ < 31U) {
        ++attempt_;
    }
    const std::uint32_t jitter_span = delay / 4U;
    const std::uint32_t total = delay + ((jitter_span == 0U) ? 0U : (random % (jitter_span + 1U)));
    return (total > max_ms_) ? max_ms_ : total;
}

}  // namespace airoxr::web
