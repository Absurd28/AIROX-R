// SPDX-License-Identifier: Apache-2.0
// TokenVerifier: valid tokens pass once; forged, expired, too long-lived,
// mismatched, replayed and malformed tokens are refused.
#include <array>

#include "airoxr/token.hpp"
#include "check.hpp"
#include "crypto_helpers.hpp"

namespace {

using airoxr::NonceSlot;
using airoxr::Span;
using airoxr::TokenError;
using airoxr::TokenVerifier;
using airoxr::TrustedKey;
using airoxr::test::kSecond;
using airoxr::test::sign;
using airoxr::test::SignedBytes;
using airoxr::test::TestSigner;

constexpr std::int64_t kNow = 1800000000LL * kSecond;  // January 2027

bool fails_with(const airoxr::Status<TokenError>& s, TokenError e) {
    return !s.has_value() && s.error() == e;
}

airoxr::Status<TokenError> check(TokenVerifier& v, const SignedBytes& b, const char* action,
                                 const char* target, std::int64_t now = kNow) {
    return v.verify(b.data.data(), b.len, action, target, now);
}

void test_valid_token_once() {
    const TestSigner op(1, 7);
    const std::array<TrustedKey, 1> keys = {op.trusted()};
    std::array<NonceSlot, 4> slots{};
    TokenVerifier v(keys, slots);

    const SignedBytes t = sign(op, "MotorEnable", "axis/0", 0xA1, kNow + 60 * kSecond);
    CHECK(t.len > 0);
    CHECK(check(v, t, "MotorEnable", "axis/0").has_value());
    CHECK(fails_with(check(v, t, "MotorEnable", "axis/0"), TokenError::kReplayed));

    // A second token with its own nonce is fine.
    const SignedBytes u = sign(op, "MotorEnable", "axis/0", 0xA2, kNow + 60 * kSecond);
    CHECK(check(v, u, "MotorEnable", "axis/0").has_value());
}

void test_forged_tokens() {
    const TestSigner op(1, 7);
    const TestSigner intruder(2, 7);  // same key id, different key
    const std::array<TrustedKey, 1> keys = {op.trusted()};
    std::array<NonceSlot, 4> slots{};
    TokenVerifier v(keys, slots);

    // Signed by the wrong key.
    const SignedBytes forged = sign(intruder, "MotorEnable", "axis/0", 1, kNow + kSecond);
    CHECK(fails_with(check(v, forged, "MotorEnable", "axis/0"), TokenError::kBadSignature));

    // A genuine token whose target was edited after signing.
    SignedBytes edited = sign(op, "MotorEnable", "axis/0", 2, kNow + kSecond);
    std::size_t pos = 0;
    for (std::size_t i = 0; i + 6 <= edited.len; ++i) {
        if (std::memcmp(&edited.data[i], "axis/0", 6) == 0) {
            pos = i;
        }
    }
    CHECK(pos > 0);
    edited.data[pos + 5] = '1';  // "axis/1"
    CHECK(fails_with(check(v, edited, "MotorEnable", "axis/1"), TokenError::kBadSignature));

    // A flipped signature bit.
    SignedBytes flipped = sign(op, "MotorEnable", "axis/0", 3, kNow + kSecond);
    flipped.data[flipped.len - 1] ^= 0x80U;
    CHECK(fails_with(check(v, flipped, "MotorEnable", "axis/0"), TokenError::kBadSignature));

    // An unknown key id.
    const TestSigner stranger(3, 9);
    const SignedBytes unknown = sign(stranger, "MotorEnable", "axis/0", 4, kNow + kSecond);
    CHECK(fails_with(check(v, unknown, "MotorEnable", "axis/0"), TokenError::kUnknownKey));

    // None of the refused tokens used a nonce: the genuine nonce 3 still works.
    const SignedBytes good = sign(op, "MotorEnable", "axis/0", 3, kNow + kSecond);
    CHECK(check(v, good, "MotorEnable", "axis/0").has_value());
}

void test_time_limits() {
    const TestSigner op(1, 7);
    const std::array<TrustedKey, 1> keys = {op.trusted()};
    std::array<NonceSlot, 4> slots{};
    TokenVerifier v(keys, slots, 300 * kSecond);

    const SignedBytes t = sign(op, "Reboot", "node", 1, kNow + 10 * kSecond);
    CHECK(fails_with(check(v, t, "Reboot", "node", kNow + 10 * kSecond), TokenError::kExpired));
    CHECK(fails_with(check(v, t, "Reboot", "node", kNow + 11 * kSecond), TokenError::kExpired));

    const SignedBytes long_lived = sign(op, "Reboot", "node", 2, kNow + 301 * kSecond);
    CHECK(fails_with(check(v, long_lived, "Reboot", "node"), TokenError::kTooLongLived));
    const SignedBytes just_right = sign(op, "Reboot", "node", 3, kNow + 300 * kSecond);
    CHECK(check(v, just_right, "Reboot", "node").has_value());

    // The Kconfig default is what a verifier without the argument uses.
    CHECK(airoxr::kTokenMaxLifetimeNs ==
          static_cast<std::int64_t>(CONFIG_AIROXR_TOKEN_MAX_LIFETIME_S) * kSecond);
}

void test_action_and_target_must_match() {
    const TestSigner op(1, 7);
    const std::array<TrustedKey, 1> keys = {op.trusted()};
    std::array<NonceSlot, 4> slots{};
    TokenVerifier v(keys, slots);

    const SignedBytes t = sign(op, "MotorEnable", "axis/0", 1, kNow + kSecond);
    CHECK(fails_with(check(v, t, "FlashFirmware", "axis/0"), TokenError::kWrongAction));
    CHECK(fails_with(check(v, t, "MotorEnable", "axis/1"), TokenError::kWrongTarget));
    CHECK(fails_with(check(v, t, "MotorEnable", "axis/"), TokenError::kWrongTarget));
    CHECK(fails_with(check(v, t, "MotorEnable", "axis/00"), TokenError::kWrongTarget));
    // Refusals above did not use the nonce.
    CHECK(check(v, t, "MotorEnable", "axis/0").has_value());
}

void test_malformed() {
    const TestSigner op(1, 7);
    const std::array<TrustedKey, 1> keys = {op.trusted()};
    std::array<NonceSlot, 4> slots{};
    TokenVerifier v(keys, slots);

    const SignedBytes t = sign(op, "MotorEnable", "axis/0", 1, kNow + kSecond);
    CHECK(fails_with(v.verify(t.data.data(), t.len - 1, "MotorEnable", "axis/0", kNow),
                     TokenError::kMalformed));
    CHECK(fails_with(v.verify(t.data.data(), 0, "MotorEnable", "axis/0", kNow),
                     TokenError::kMalformed));
    CHECK(fails_with(v.verify(nullptr, 10, "MotorEnable", "axis/0", kNow), TokenError::kMalformed));
    CHECK(fails_with(v.verify(t.data.data(), t.len, nullptr, "axis/0", kNow),
                     TokenError::kMalformed));
    SignedBytes bad_header = t;
    bad_header.data[1] = 0x00;  // big-endian CDR: not accepted
    CHECK(fails_with(check(v, bad_header, "MotorEnable", "axis/0"), TokenError::kMalformed));
}

void test_replay_cache_full_then_frees() {
    const TestSigner op(1, 7);
    const std::array<TrustedKey, 1> keys = {op.trusted()};
    std::array<NonceSlot, 2> slots{};
    TokenVerifier v(keys, slots);

    const SignedBytes a = sign(op, "Reboot", "node", 1, kNow + 5 * kSecond);
    const SignedBytes b = sign(op, "Reboot", "node", 2, kNow + 50 * kSecond);
    const SignedBytes c = sign(op, "Reboot", "node", 3, kNow + 60 * kSecond);
    CHECK(check(v, a, "Reboot", "node").has_value());
    CHECK(check(v, b, "Reboot", "node").has_value());
    // Both slots hold unexpired nonces: refuse rather than forget one.
    CHECK(fails_with(check(v, c, "Reboot", "node"), TokenError::kReplayCacheFull));
    // Once a's token has expired its slot is reused; b is still remembered.
    const std::int64_t later = kNow + 6 * kSecond;
    CHECK(check(v, c, "Reboot", "node", later).has_value());
    CHECK(fails_with(check(v, b, "Reboot", "node", later), TokenError::kReplayed));
}

void test_names() {
    CHECK_STREQ(airoxr::to_string(TokenError::kBadSignature), "bad-signature");
    CHECK_STREQ(airoxr::to_string(TokenError::kReplayCacheFull), "replay-cache-full");
    CHECK_STREQ(airoxr::to_string(static_cast<TokenError>(200)), "unknown");
}

}  // namespace

AIROXR_TEST_MAIN(token) {
    test_valid_token_once();
    test_forged_tokens();
    test_time_limits();
    test_action_and_target_must_match();
    test_malformed();
    test_replay_cache_full_then_frees();
    test_names();
    return airoxr::test::finish("test_token");
}
