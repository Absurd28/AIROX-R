// SPDX-License-Identifier: Apache-2.0
// Decisions that keep the board up 24/7: when to restart on a fragmented
// heap, and how long to wait before reconnecting. Pure logic, host-tested.
#pragma once

#include <cstdint>

namespace airoxr::web {

/// Restart when the largest free heap block stays below min_block bytes for
/// at least hold_ms. One good sample resets the timer.
class HeapPolicy {
  public:
    HeapPolicy(std::uint32_t min_block, std::uint32_t hold_ms) noexcept
        : min_block_(min_block), hold_ms_(hold_ms) {}

    /// Feed one sample; returns true when a restart is due.
    bool sample(std::uint32_t now_ms, std::uint32_t max_free_block) noexcept;

  private:
    std::uint32_t min_block_;
    std::uint32_t hold_ms_;
    std::uint32_t low_since_ = 0;
    bool low_ = false;
};

/// Exponential backoff: first, 2x first, 4x ..., plus up to 25% jitter from
/// the caller's random value, never more than max. reset() after a success.
class Backoff {
  public:
    Backoff(std::uint32_t first_ms, std::uint32_t max_ms) noexcept
        : first_ms_(first_ms), max_ms_(max_ms) {}

    std::uint32_t next(std::uint32_t random) noexcept;
    void reset() noexcept { attempt_ = 0; }
    [[nodiscard]] std::uint32_t attempts() const noexcept { return attempt_; }

  private:
    std::uint32_t first_ms_;
    std::uint32_t max_ms_;
    std::uint32_t attempt_ = 0;
};

}  // namespace airoxr::web
