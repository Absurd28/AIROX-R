// SPDX-License-Identifier: Apache-2.0
// Transport: how a node's messages leave it. Core talks to this interface;
// ZenohTransport (zenoh_transport.hpp) is the real one, LoopbackTransport
// (below) delivers inside one process for tests.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/fixed.hpp"
#include "airoxr/result.hpp"
#include "airoxr/span.hpp"

namespace airoxr {

enum class TransportError : std::uint8_t {
    kNotOpen,   ///< No session (not connected to a router).
    kBadKey,    ///< Empty or malformed key expression.
    kTooLarge,  ///< Payload larger than CONFIG_AIROXR_TRANSPORT_MTU.
    kFull,      ///< No free subscription or token slot.
    kBackend,   ///< The transport library reported an error.
};

const char* to_string(TransportError error) noexcept;

/// Called for each sample received. The spans are valid only during the call.
using SampleFn = void (*)(Span<const std::uint8_t> payload, Span<const std::uint8_t> attachment,
                          void* ctx) noexcept;

class Transport {
  public:
    /// Send payload on key, with an optional attachment.
    virtual Status<TransportError> publish(const char* key, Span<const std::uint8_t> payload,
                                           Span<const std::uint8_t> attachment) noexcept = 0;
    /// Call fn for every sample whose key matches key_expr ("**" matches any
    /// remaining chunks).
    virtual Status<TransportError> subscribe(const char* key_expr, SampleFn fn,
                                             void* ctx) noexcept = 0;
    /// Announce key in the liveliness space while the transport is open.
    virtual Status<TransportError> declare_token(const char* key) noexcept = 0;
    /// Hex session id, used in ROS 2 liveliness tokens.
    [[nodiscard]] virtual const char* session_id() const noexcept = 0;

  protected:
    Transport() = default;
    ~Transport() = default;
    Transport(const Transport&) = default;
    Transport& operator=(const Transport&) = default;
    Transport(Transport&&) = default;
    Transport& operator=(Transport&&) = default;
};

/// True if key matches key_expr, where a "**" chunk matches zero or more
/// chunks and "*" matches exactly one. (Enough of Zenoh's rules for tests.)
[[nodiscard]] bool key_matches(const char* key_expr, const char* key) noexcept;

/// Delivers each publish synchronously to matching subscribers in this
/// process. Tokens are recorded so tests can read them.
class LoopbackTransport final : public Transport {
  public:
    static constexpr std::size_t kMaxSubscriptions = 8;
    static constexpr std::size_t kMaxTokens = 16;  // as ZenohTransport
    static constexpr std::size_t kMaxKey = 383;

    Status<TransportError> publish(const char* key, Span<const std::uint8_t> payload,
                                   Span<const std::uint8_t> attachment) noexcept override;
    Status<TransportError> subscribe(const char* key_expr, SampleFn fn,
                                     void* ctx) noexcept override;
    Status<TransportError> declare_token(const char* key) noexcept override;
    [[nodiscard]] const char* session_id() const noexcept override { return "a1b2c3d4"; }

    [[nodiscard]] std::size_t token_count() const noexcept { return token_count_; }
    [[nodiscard]] const char* token(std::size_t i) const noexcept {
        return (i < token_count_) ? tokens_.at(i).c_str() : "";
    }
    /// Key of the last publish (for tests).
    [[nodiscard]] const char* last_key() const noexcept { return last_key_.c_str(); }

  private:
    struct Subscription {
        FixedString<kMaxKey> key_expr;
        SampleFn fn = nullptr;
        void* ctx = nullptr;
    };
    std::array<Subscription, kMaxSubscriptions> subs_{};
    std::size_t sub_count_ = 0;
    std::array<FixedString<kMaxKey>, kMaxTokens> tokens_{};
    std::size_t token_count_ = 0;
    FixedString<kMaxKey> last_key_;
};

}  // namespace airoxr
