// SPDX-License-Identifier: Apache-2.0
// SyncedSink: makes an ActionSink safe to share between threads (the broker
// and the watchdog's monitor thread both write the action log).
#pragma once

#include "airoxr/action_log.hpp"
#include "airoxr/pal.hpp"

namespace airoxr {

class SyncedSink final : public ActionSink {
  public:
    explicit SyncedSink(ActionSink& inner) noexcept : inner_(inner) {}

    Result<std::uint64_t, LogError> append(const ActionRecord& record) noexcept override {
        const pal::LockGuard lock(mutex_);
        return inner_.append(record);
    }

    /// Run fn(inner sink, ctx) with the lock held (to read or verify the log).
    template <typename Fn>
    auto with_lock(Fn&& fn) noexcept {
        const pal::LockGuard lock(mutex_);
        return fn(inner_);
    }

  private:
    ActionSink& inner_;
    pal::Mutex mutex_;
};

}  // namespace airoxr
