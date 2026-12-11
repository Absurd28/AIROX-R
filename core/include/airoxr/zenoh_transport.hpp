// SPDX-License-Identifier: Apache-2.0
// ZenohTransport: the real Transport, on zenoh-pico 1.10.2, the same code on
// Linux and Zephyr. It connects in client mode to a Zenoh router (rmw_zenoh's
// rmw_zenohd, or zenohd), so AIROX-R nodes and stock ROS 2 nodes using
// rmw_zenoh_cpp see each other's topics with no bridge.
//
// Built only with CONFIG_AIROXR_TRANSPORT_ZENOH. zenoh-pico's types stay in
// zenoh_transport.cpp; this header does not include them.
//
// With the cooperative PAL (no threads), zenoh-pico is built single-threaded
// and open() starts a periodic task that calls poll(): it reads, keeps the
// lease alive and reconnects. Subscription callbacks then run inside poll().
#pragma once

#include "airoxr/config.h"

#ifdef CONFIG_AIROXR_TRANSPORT_ZENOH

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/fixed.hpp"
#include "airoxr/pal.hpp"
#include "airoxr/transport.hpp"

namespace airoxr {

class ZenohTransport final : public Transport {
  public:
    static constexpr std::size_t kMaxSubscriptions = 8;
    static constexpr std::size_t kMaxTokens = 16;
    /// Largest attachment kept on receive (rmw_zenoh's is 33 bytes).
    static constexpr std::size_t kMaxAttachment = 64;

    ZenohTransport() noexcept;
    ~ZenohTransport();
    ZenohTransport(const ZenohTransport&) = delete;
    ZenohTransport& operator=(const ZenohTransport&) = delete;
    ZenohTransport(ZenohTransport&&) = delete;
    ZenohTransport& operator=(ZenohTransport&&) = delete;

    /// Connect, in client mode, to the router at locator ("tcp/host:7447").
    Status<TransportError> open(const char* locator = CONFIG_AIROXR_ZENOH_LOCATOR) noexcept;
    /// Undeclare everything and close the session. Safe to call twice.
    void close() noexcept;
    [[nodiscard]] bool is_open() const noexcept { return open_; }

    Status<TransportError> publish(const char* key, Span<const std::uint8_t> payload,
                                   Span<const std::uint8_t> attachment) noexcept override;
    /// fn runs on zenoh-pico's receive thread (cooperative PAL: inside
    /// poll()), one sample at a time.
    Status<TransportError> subscribe(const char* key_expr, SampleFn fn,
                                     void* ctx) noexcept override;
    Status<TransportError> declare_token(const char* key) noexcept override;
    [[nodiscard]] const char* session_id() const noexcept override { return zid_.c_str(); }

    /// Service the session once: read what has arrived, send keep-alives,
    /// reconnect. Only needed (and only does something) when zenoh-pico is
    /// single-threaded; open() already runs it from a periodic task then.
    void poll() noexcept;

    /// Samples dropped on receive because they were larger than the MTU.
    [[nodiscard]] std::uint32_t dropped() const noexcept { return dropped_; }

  private:
    friend struct ZenohAccess;
    struct State;
    struct Slot {
        ZenohTransport* self = nullptr;
        SampleFn fn = nullptr;
        void* ctx = nullptr;
    };
    static constexpr std::size_t kStateSize = 1024;

    State& state() noexcept;
#ifdef CONFIG_AIROXR_PAL_COOPERATIVE
    static void poll_task(void* self) noexcept;
    pal::PeriodicTask poller_;
#endif

    alignas(std::max_align_t) std::array<unsigned char, kStateSize> storage_{};
    bool open_ = false;
    FixedString<32> zid_;
    std::array<Slot, kMaxSubscriptions> slots_{};
    std::uint32_t dropped_ = 0;
    // Receive buffers: zenoh-pico delivers samples one at a time.
    std::array<std::uint8_t, CONFIG_AIROXR_TRANSPORT_MTU> rx_{};
    std::array<std::uint8_t, kMaxAttachment> rx_attachment_{};
};

}  // namespace airoxr

#endif  // CONFIG_AIROXR_TRANSPORT_ZENOH
