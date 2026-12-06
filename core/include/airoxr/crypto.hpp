// SPDX-License-Identifier: Apache-2.0
// SHA-256 (for the hash-chained action log) and Ed25519 signature checks (for
// signed confirmation tokens). No heap, no exceptions; usable on Nano.
//
// SHA-256 follows FIPS 180-4. Ed25519 (RFC 8032) comes from Monocypher 4.0.3
// (third_party/monocypher), which is audited and has no dependencies.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace airoxr {

inline constexpr std::size_t kSha256Size = 32;
using Sha256Digest = std::array<std::uint8_t, kSha256Size>;

/// Incremental SHA-256: update() any number of times, then finish() once.
class Sha256 {
  public:
    Sha256() noexcept;
    void update(const std::uint8_t* data, std::size_t len) noexcept;
    /// The digest. The object must not be used afterwards.
    [[nodiscard]] Sha256Digest finish() noexcept;

  private:
    void compress() noexcept;  // one block from block_

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> block_{};
    std::size_t block_len_ = 0;
    std::uint64_t total_len_ = 0;
};

/// One-shot SHA-256.
[[nodiscard]] Sha256Digest sha256(const std::uint8_t* data, std::size_t len) noexcept;

inline constexpr std::size_t kEd25519PublicKeySize = 32;
inline constexpr std::size_t kEd25519SignatureSize = 64;
using Ed25519PublicKey = std::array<std::uint8_t, kEd25519PublicKeySize>;
using Ed25519Signature = std::array<std::uint8_t, kEd25519SignatureSize>;

/// True if signature is a valid Ed25519 signature of message under public_key.
[[nodiscard]] bool verify_ed25519(const Ed25519Signature& signature,
                                  const Ed25519PublicKey& public_key, const std::uint8_t* message,
                                  std::size_t message_len) noexcept;

/// Compare two byte ranges in constant time (for secrets and MACs).
[[nodiscard]] bool equal_constant_time(const std::uint8_t* a, const std::uint8_t* b,
                                       std::size_t len) noexcept;

}  // namespace airoxr
