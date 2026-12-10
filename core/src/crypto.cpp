// SPDX-License-Identifier: Apache-2.0
#include "airoxr/crypto.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iterator>

extern "C" {
#include "monocypher-ed25519.h"
}

namespace airoxr {

namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U,
    0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU,
    0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU,
    0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
    0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
    0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U,
    0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U,
    0xc67178f2U,
};

constexpr std::uint32_t rotr(std::uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32U - n));
}

}  // namespace

Sha256::Sha256() noexcept
    : state_{
          0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
          0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
      } {}

// SHA-256 is defined by indexed loops over fixed-size arrays (FIPS 180-4,
// section 6.2). Every loop bound below is a constant no larger than the array
// it indexes, so the two bounds checks are off for this block only.
// NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)

void Sha256::compress() noexcept {
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i) {
        const std::size_t b = 4 * i;
        w[i] = (static_cast<std::uint32_t>(block_[b]) << 24U) |
               (static_cast<std::uint32_t>(block_[b + 1]) << 16U) |
               (static_cast<std::uint32_t>(block_[b + 2]) << 8U) |
               static_cast<std::uint32_t>(block_[b + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3U);
        const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10U);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];
    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const std::uint32_t ch = (e & f) ^ (~e & g);
        const std::uint32_t t1 = h + s1 + ch + kRoundConstants[i] + w[i];
        const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::update(const std::uint8_t* data, std::size_t len) noexcept {
    if (data == nullptr || len == 0) {
        return;
    }
    total_len_ += len;
    std::size_t i = 0;
    while (i < len) {
        const std::size_t take = std::min(len - i, block_.size() - block_len_);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        std::memcpy(&block_[block_len_], data + i, take);
        block_len_ += take;
        i += take;
        if (block_len_ == block_.size()) {
            compress();
            block_len_ = 0;
        }
    }
}

Sha256Digest Sha256::finish() noexcept {
    const std::uint64_t bit_len = total_len_ * 8U;
    block_[block_len_] = 0x80;
    ++block_len_;
    if (block_len_ > 56) {
        std::fill(std::next(block_.begin(), static_cast<std::ptrdiff_t>(block_len_)), block_.end(),
                  std::uint8_t{0});
        compress();
        block_len_ = 0;
    }
    std::fill(std::next(block_.begin(), static_cast<std::ptrdiff_t>(block_len_)),
              std::next(block_.begin(), 56), std::uint8_t{0});
    for (std::size_t i = 0; i < 8; ++i) {
        block_[56 + i] = static_cast<std::uint8_t>(bit_len >> (8U * (7U - i)));
    }
    compress();

    Sha256Digest out{};
    for (std::size_t i = 0; i < 8; ++i) {
        out[(4 * i)] = static_cast<std::uint8_t>(state_[i] >> 24U);
        out[(4 * i) + 1] = static_cast<std::uint8_t>(state_[i] >> 16U);
        out[(4 * i) + 2] = static_cast<std::uint8_t>(state_[i] >> 8U);
        out[(4 * i) + 3] = static_cast<std::uint8_t>(state_[i]);
    }
    return out;
}
// NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)

Sha256Digest sha256(const std::uint8_t* data, std::size_t len) noexcept {
    Sha256 h;
    h.update(data, len);
    return h.finish();
}

bool verify_ed25519(const Ed25519Signature& signature, const Ed25519PublicKey& public_key,
                    const std::uint8_t* message, std::size_t message_len) noexcept {
    if (message == nullptr && message_len != 0) {
        return false;
    }
    return crypto_ed25519_check(signature.data(), public_key.data(), message, message_len) == 0;
}

bool equal_constant_time(const std::uint8_t* a, const std::uint8_t* b, std::size_t len) noexcept {
    unsigned diff = 0U;
    for (std::size_t i = 0; i < len; ++i) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        diff |= static_cast<unsigned>(a[i]) ^ static_cast<unsigned>(b[i]);
    }
    return diff == 0U;
}

}  // namespace airoxr
