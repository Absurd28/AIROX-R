// SPDX-License-Identifier: Apache-2.0
// Signed confirmation tokens: how a person approves one configure or hazardous
// action. A token names the action and target, carries a random nonce and an
// expiry, and is signed with Ed25519 by an operator key. TokenVerifier checks,
// in this order:
//
//   1. the encoding, and that the key id is one of the trusted keys;
//   2. the signature over the token's CDR encoding;
//   3. the expiry, and that the token does not live longer than allowed;
//   4. that the token names exactly this action and target;
//   5. that its nonce has not been used (then the nonce is remembered).
//
// A token is consumed only when all five pass. The replay cache's storage
// comes from the caller, so its size fits the device. While every slot holds
// an unexpired nonce, new tokens are refused (kReplayCacheFull) rather than
// forgetting a nonce that could then be replayed.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/config.h"
#include "airoxr/crypto.hpp"
#include "airoxr/result.hpp"
#include "airoxr/span.hpp"

namespace airoxr {

inline constexpr std::size_t kNonceSize = 16;
using Nonce = std::array<std::uint8_t, kNonceSize>;

/// Longest a token may live (CONFIG_AIROXR_TOKEN_MAX_LIFETIME_S), in ns.
inline constexpr std::int64_t kTokenMaxLifetimeNs =
    static_cast<std::int64_t>(CONFIG_AIROXR_TOKEN_MAX_LIFETIME_S) * 1000000000LL;

/// An operator public key the device trusts, and the id tokens use to name it.
struct TrustedKey {
    std::uint8_t id = 0;
    Ed25519PublicKey public_key{};
};

/// One remembered nonce.
struct NonceSlot {
    Nonce nonce{};
    std::int64_t expires_ns = 0;
    bool used = false;
};

enum class TokenError : std::uint8_t {
    kMalformed,        ///< Not a valid SignedConfirmation encoding.
    kUnknownKey,       ///< key_id names no trusted key.
    kBadSignature,     ///< Signature does not match the token and the key.
    kExpired,          ///< Now is at or past the expiry.
    kTooLongLived,     ///< Expiry is further ahead than the maximum lifetime.
    kWrongAction,      ///< Token is for a different action.
    kWrongTarget,      ///< Token is for a different target.
    kReplayed,         ///< Nonce was already used.
    kReplayCacheFull,  ///< No free slot to remember the nonce; try again later.
};

const char* to_string(TokenError error) noexcept;

class TokenVerifier {
  public:
    /// keys and slots must outlive the verifier.
    TokenVerifier(Span<const TrustedKey> keys, Span<NonceSlot> slots,
                  std::int64_t max_lifetime_ns = kTokenMaxLifetimeNs) noexcept;

    /// Check a SignedConfirmation (CDR bytes) for this action and target at
    /// wall-clock time now_ns (ns since the Unix epoch). On success the nonce
    /// is consumed.
    Status<TokenError> verify(const std::uint8_t* data, std::size_t len, const char* action,
                              const char* target, std::int64_t now_ns) noexcept;

  private:
    Span<const TrustedKey> keys_;
    Span<NonceSlot> slots_;
    std::int64_t max_lifetime_ns_;
};

}  // namespace airoxr
