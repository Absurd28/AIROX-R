// SPDX-License-Identifier: Apache-2.0
#include "airoxr/transport.hpp"

#include <cstring>
#include <iterator>

namespace airoxr {

namespace {

/// Length of the chunk starting at s (up to '/' or the end).
std::size_t chunk_len(const char* s) noexcept {
    const char* slash = std::strchr(s, '/');
    return (slash == nullptr) ? std::strlen(s) : static_cast<std::size_t>(slash - s);
}

/// Start of the chunk after the one at s, or nullptr if s is the last.
const char* next_chunk(const char* s) noexcept {
    const char* slash = std::strchr(s, '/');
    return (slash == nullptr) ? nullptr : std::next(slash);
}

// Recursion only for "**", once per chunk of the key, so its depth is bounded
// by the number of chunks in a key (at most a few hundred bytes long).
// NOLINTNEXTLINE(misc-no-recursion)
bool match_from(const char* expr, const char* key) noexcept {
    while (expr != nullptr) {
        const std::size_t elen = chunk_len(expr);
        if (elen == 2 && std::strncmp(expr, "**", 2) == 0) {
            const char* rest = next_chunk(expr);
            if (rest == nullptr) {
                return true;  // trailing ** matches everything left, even nothing
            }
            // Try ** as zero, one, two, ... chunks.
            for (const char* k = key; k != nullptr; k = next_chunk(k)) {
                if (match_from(rest, k)) {
                    return true;
                }
            }
            return false;
        }
        if (key == nullptr) {
            return false;
        }
        const std::size_t klen = chunk_len(key);
        const bool star = elen == 1 && *expr == '*';
        if (!star && (elen != klen || std::strncmp(expr, key, elen) != 0)) {
            return false;
        }
        expr = next_chunk(expr);
        key = next_chunk(key);
    }
    return key == nullptr;
}

}  // namespace

const char* to_string(TransportError error) noexcept {
    switch (error) {
        case TransportError::kNotOpen:
            return "not-open";
        case TransportError::kBadKey:
            return "bad-key";
        case TransportError::kTooLarge:
            return "too-large";
        case TransportError::kFull:
            return "full";
        case TransportError::kBackend:
            return "backend";
    }
    return "unknown";
}

bool key_matches(const char* key_expr, const char* key) noexcept {
    if (key_expr == nullptr || key == nullptr || *key_expr == '\0' || *key == '\0') {
        return false;
    }
    return match_from(key_expr, key);
}

Status<TransportError> LoopbackTransport::publish(const char* key, Span<const std::uint8_t> payload,
                                                  Span<const std::uint8_t> attachment) noexcept {
    if (key == nullptr || *key == '\0' || !last_key_.assign(key)) {
        return make_error(TransportError::kBadKey);
    }
    for (std::size_t i = 0; i < sub_count_; ++i) {
        const Subscription& s = subs_.at(i);
        if (key_matches(s.key_expr.c_str(), key)) {
            s.fn(payload, attachment, s.ctx);
        }
    }
    return Ok{};
}

Status<TransportError> LoopbackTransport::subscribe(const char* key_expr, SampleFn fn,
                                                    void* ctx) noexcept {
    if (sub_count_ == subs_.size()) {
        return make_error(TransportError::kFull);
    }
    Subscription& s = subs_.at(sub_count_);
    if (key_expr == nullptr || *key_expr == '\0' || fn == nullptr || !s.key_expr.assign(key_expr)) {
        return make_error(TransportError::kBadKey);
    }
    s.fn = fn;
    s.ctx = ctx;
    ++sub_count_;
    return Ok{};
}

Status<TransportError> LoopbackTransport::declare_token(const char* key) noexcept {
    if (token_count_ == tokens_.size()) {
        return make_error(TransportError::kFull);
    }
    if (key == nullptr || *key == '\0' || !tokens_.at(token_count_).assign(key)) {
        return make_error(TransportError::kBadKey);
    }
    ++token_count_;
    return Ok{};
}

}  // namespace airoxr
