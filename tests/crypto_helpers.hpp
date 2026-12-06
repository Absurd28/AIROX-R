// SPDX-License-Identifier: Apache-2.0
// Test helpers: hex decoding and a token signer. Core only verifies
// signatures; tests sign with Monocypher directly, as an operator tool would.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "airoxr/cdr.hpp"
#include "airoxr/crypto.hpp"
#include "airoxr/msg_containers.hpp"
#include "airoxr/token.hpp"
#include "airoxr_msgs/msg/confirmation_token.hpp"
#include "airoxr_msgs/msg/signed_confirmation.hpp"
#include "monocypher-ed25519.h"

namespace airoxr::test {

inline int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/// Decode hex into out; returns the number of bytes, or 0 on bad input.
inline std::size_t from_hex(const char* hex, std::uint8_t* out, std::size_t cap) {
    const std::size_t len = std::strlen(hex);
    if (len % 2 != 0 || len / 2 > cap) return 0;
    for (std::size_t i = 0; i < len / 2; ++i) {
        const int hi = hex_digit(hex[2 * i]);
        const int lo = hex_digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return 0;
        out[i] = static_cast<std::uint8_t>(hi * 16 + lo);
    }
    return len / 2;
}

template <std::size_t N>
std::array<std::uint8_t, N> hex_array(const char* hex) {
    std::array<std::uint8_t, N> a{};
    from_hex(hex, a.data(), N);
    return a;
}

inline constexpr std::int64_t kSecond = 1000000000LL;

/// An operator key pair derived from a one-byte seed (tests only).
struct TestSigner {
    std::array<std::uint8_t, 64> secret{};
    Ed25519PublicKey public_key{};
    std::uint8_t key_id = 0;

    TestSigner(std::uint8_t seed_byte, std::uint8_t id) : key_id(id) {
        std::array<std::uint8_t, 32> seed{};
        seed.fill(seed_byte);
        crypto_ed25519_key_pair(secret.data(), public_key.data(), seed.data());
    }

    [[nodiscard]] TrustedKey trusted() const { return TrustedKey{key_id, public_key}; }

    /// A token for action/target, expiring at expires_ns, with a nonce made of nonce_byte.
    [[nodiscard]] airoxr_msgs::msg::ConfirmationToken token(const char* action, const char* target,
                                                            std::uint8_t nonce_byte,
                                                            std::int64_t expires_ns) const {
        airoxr_msgs::msg::ConfirmationToken t{};
        msg_set(t.action, action);
        msg_set(t.target, target);
        t.nonce.fill(nonce_byte);
        t.expires.sec = static_cast<std::int32_t>(expires_ns / kSecond);
        t.expires.nanosec = static_cast<std::uint32_t>(expires_ns % kSecond);
        t.key_id = key_id;
        return t;
    }

    /// Sign token and encode the SignedConfirmation into out. Returns its length (0 on error).
    std::size_t sign(const airoxr_msgs::msg::ConfirmationToken& t, std::uint8_t* out,
                     std::size_t cap) const {
        std::array<std::uint8_t, 256> bytes{};
        const auto n = serialize(t, bytes.data(), bytes.size());
        if (!n) return 0;
        airoxr_msgs::msg::SignedConfirmation s{};
        s.token = t;
        crypto_ed25519_sign(s.signature.data(), secret.data(), bytes.data(), n.value());
        const auto m = serialize(s, out, cap);
        return m ? m.value() : 0;
    }
};

/// A signed token in a fixed buffer.
struct SignedBytes {
    std::array<std::uint8_t, 320> data{};
    std::size_t len = 0;
};

inline SignedBytes sign(const TestSigner& signer, const char* action, const char* target,
                        std::uint8_t nonce_byte, std::int64_t expires_ns) {
    SignedBytes b;
    b.len = signer.sign(signer.token(action, target, nonce_byte, expires_ns), b.data.data(),
                        b.data.size());
    return b;
}

}  // namespace airoxr::test
