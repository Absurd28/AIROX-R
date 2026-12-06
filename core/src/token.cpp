// SPDX-License-Identifier: Apache-2.0
#include "airoxr/token.hpp"

#include <cstring>

#include "airoxr/cdr.hpp"
#include "airoxr_msgs/msg/confirmation_token.hpp"
#include "airoxr_msgs/msg/signed_confirmation.hpp"

namespace airoxr {

namespace {

constexpr std::int64_t kNsPerSecond = 1000000000LL;
// A ConfirmationToken encodes to at most 4 + 2 * (8 + 65) + 16 + 8 + 1 bytes.
constexpr std::size_t kTokenCdrMax = 256;

template <typename S>
bool equals(const S& s, const char* text) noexcept {
    const std::size_t n = std::strlen(text);
    return s.size() == n && (n == 0 || std::memcmp(s.data(), text, n) == 0);
}

}  // namespace

const char* to_string(TokenError error) noexcept {
    switch (error) {
        case TokenError::kMalformed:
            return "malformed";
        case TokenError::kUnknownKey:
            return "unknown-key";
        case TokenError::kBadSignature:
            return "bad-signature";
        case TokenError::kExpired:
            return "expired";
        case TokenError::kTooLongLived:
            return "too-long-lived";
        case TokenError::kWrongAction:
            return "wrong-action";
        case TokenError::kWrongTarget:
            return "wrong-target";
        case TokenError::kReplayed:
            return "replayed";
        case TokenError::kReplayCacheFull:
            return "replay-cache-full";
    }
    return "unknown";
}

TokenVerifier::TokenVerifier(Span<const TrustedKey> keys, Span<NonceSlot> slots,
                             std::int64_t max_lifetime_ns) noexcept
    : keys_(keys), slots_(slots), max_lifetime_ns_(max_lifetime_ns) {}

Status<TokenError> TokenVerifier::verify(const std::uint8_t* data, std::size_t len,
                                         const char* action, const char* target,
                                         std::int64_t now_ns) noexcept {
    if (data == nullptr || action == nullptr || target == nullptr) {
        return make_error(TokenError::kMalformed);
    }

    // 1. Encoding and key.
    airoxr_msgs::msg::SignedConfirmation signed_token{};
    if (!deserialize(data, len, signed_token)) {
        return make_error(TokenError::kMalformed);
    }
    const auto& token = signed_token.token;
    const TrustedKey* key = nullptr;
    for (const TrustedKey& k : keys_) {
        if (k.id == token.key_id) {
            key = &k;
            break;
        }
    }
    if (key == nullptr) {
        return make_error(TokenError::kUnknownKey);
    }

    // 2. Signature, over the token's own canonical encoding.
    std::array<std::uint8_t, kTokenCdrMax> signed_bytes{};
    const auto encoded = serialize(token, signed_bytes.data(), signed_bytes.size());
    if (!encoded) {
        return make_error(TokenError::kMalformed);
    }
    if (!verify_ed25519(signed_token.signature, key->public_key, signed_bytes.data(),
                        encoded.value())) {
        return make_error(TokenError::kBadSignature);
    }

    // 3. Time. builtin_interfaces/Time has int32 seconds (good until 2038, as in ROS 2).
    if (token.expires.nanosec >= static_cast<std::uint32_t>(kNsPerSecond)) {
        return make_error(TokenError::kMalformed);
    }
    const std::int64_t expires_ns = (static_cast<std::int64_t>(token.expires.sec) * kNsPerSecond) +
                                    static_cast<std::int64_t>(token.expires.nanosec);
    if (now_ns >= expires_ns) {
        return make_error(TokenError::kExpired);
    }
    if (expires_ns - now_ns > max_lifetime_ns_) {
        return make_error(TokenError::kTooLongLived);
    }

    // 4. This exact action and target.
    if (!equals(token.action, action)) {
        return make_error(TokenError::kWrongAction);
    }
    if (!equals(token.target, target)) {
        return make_error(TokenError::kWrongTarget);
    }

    // 5. Replay. Free the slots of expired nonces first: an expired token is
    // refused at step 3 anyway, so forgetting its nonce cannot allow a replay.
    NonceSlot* free_slot = nullptr;
    for (NonceSlot& slot : slots_) {
        if (slot.used && slot.expires_ns <= now_ns) {
            slot = NonceSlot{};
        }
        if (slot.used && slot.nonce == token.nonce) {
            return make_error(TokenError::kReplayed);
        }
        if (!slot.used && free_slot == nullptr) {
            free_slot = &slot;
        }
    }
    if (free_slot == nullptr) {
        return make_error(TokenError::kReplayCacheFull);
    }
    free_slot->nonce = token.nonce;
    free_slot->expires_ns = expires_ns;
    free_slot->used = true;
    return Ok{};
}

}  // namespace airoxr
