// SPDX-License-Identifier: Apache-2.0
// The action log: every permission broker decision, hash-chained.
//
// Each entry stores the previous entry's hash (prev_hash) and its own hash:
// SHA-256 of the entry's CDR encoding with the hash field set to zeros.
// Editing, removing or reordering an entry therefore breaks the chain, and
// verify() reports where.
//
// ActionLog<N> keeps the newest N entries in a ring. When an entry is
// overwritten its hash becomes the anchor: the prev_hash the oldest kept entry
// must have. (Phase 3 uploads entries to a higher tier before they are
// overwritten, so the full chain survives there.)
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/crypto.hpp"
#include "airoxr/result.hpp"
#include "airoxr_msgs/msg/action_record.hpp"

namespace airoxr {

using airoxr_msgs::msg::ActionRecord;

enum class LogError : std::uint8_t {
    kEncodeFailed,  ///< The record does not encode (a string longer than its bound).
    kWriteFailed,   ///< A sink that stores records (FileActionSink) could not write it.
};

const char* to_string(LogError error) noexcept;

/// The hash an entry must carry: SHA-256 of its CDR encoding with hash zeroed.
Result<Sha256Digest, LogError> action_record_hash(const ActionRecord& record) noexcept;

/// Where the broker writes decisions.
class ActionSink {
  public:
    /// Store a copy of record. The sink sets sequence, prev_hash and hash.
    /// Returns the sequence number given to the entry.
    virtual Result<std::uint64_t, LogError> append(const ActionRecord& record) noexcept = 0;

  protected:
    ActionSink() = default;
    ~ActionSink() = default;
    ActionSink(const ActionSink&) = default;
    ActionSink& operator=(const ActionSink&) = default;
    ActionSink(ActionSink&&) = default;
    ActionSink& operator=(ActionSink&&) = default;
};

template <std::size_t N>
class ActionLog final : public ActionSink {
    static_assert(N > 0, "ActionLog needs at least one entry");

  public:
    Result<std::uint64_t, LogError> append(const ActionRecord& record) noexcept override {
        ActionRecord entry = record;
        entry.sequence = next_sequence_;
        entry.prev_hash = last_hash_;
        const auto hash = action_record_hash(entry);
        if (!hash) {
            return make_error(hash.error());
        }
        entry.hash = hash.value();
        if (count_ == N) {
            anchor_ = entries_[head_].hash;
            head_ = (head_ + 1) % N;
            --count_;
        }
        entries_[(head_ + count_) % N] = entry;
        ++count_;
        last_hash_ = entry.hash;
        ++next_sequence_;
        return entry.sequence;
    }

    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return N; }
    [[nodiscard]] std::size_t size() const noexcept { return count_; }

    /// Entry i, oldest kept first. Precondition: i < size().
    [[nodiscard]] const ActionRecord& at(std::size_t i) const noexcept {
        return entries_[(head_ + i) % N];
    }

    /// prev_hash of the oldest kept entry: zeros until an entry is overwritten.
    [[nodiscard]] const Sha256Digest& anchor() const noexcept { return anchor_; }

    /// Ok if the chain is intact; otherwise the index (as for at()) of the
    /// first entry whose link, sequence number or hash is wrong.
    [[nodiscard]] Status<std::size_t> verify() const noexcept {
        Sha256Digest expected_prev = anchor_;
        for (std::size_t i = 0; i < count_; ++i) {
            const ActionRecord& entry = at(i);
            if (entry.prev_hash != expected_prev) {
                return make_error(i);
            }
            if (i > 0 && entry.sequence != at(i - 1).sequence + 1) {
                return make_error(i);
            }
            const auto hash = action_record_hash(entry);
            if (!hash || hash.value() != entry.hash) {
                return make_error(i);
            }
            expected_prev = entry.hash;
        }
        return Ok{};
    }

  private:
    friend struct ActionLogTestAccess;  // tests tamper with entries

    std::array<ActionRecord, N> entries_{};
    std::size_t head_ = 0;
    std::size_t count_ = 0;
    std::uint64_t next_sequence_ = 0;
    Sha256Digest last_hash_{};
    Sha256Digest anchor_{};
};

}  // namespace airoxr
