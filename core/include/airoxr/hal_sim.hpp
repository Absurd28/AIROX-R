// SPDX-License-Identifier: Apache-2.0
// Simulator device backend: devices whose hardware is the MuJoCo simulator
// (sim/airoxr_sim.py), reached over the bus. Works on every kernel, because
// it uses only Core's Transport.
//
// Each device has one key, airoxr/sim/<robot>/<device>, carrying CDR
// messages from airoxr_msgs:
//
//   SimPwmOut   publishes SimPwm when the output changes
//   SimEncoder  receives SimEncoder from the simulator
//   SimImu      receives SimImu from the simulator
//
// An input is ready only while samples arrive: before the first one, or once
// the newest is older than max_age_ns, ready() is false and reads fail. A
// controller therefore never acts on a simulator that is not running.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/hal.hpp"
#include "airoxr/pal.hpp"
#include "airoxr/transport.hpp"

namespace airoxr::hal {

inline constexpr std::size_t kSimKeyMax = 96;
using SimKey = std::array<char, kSimKeyMax>;

/// out = "airoxr/sim/<robot>/<device>". False if a name is empty, contains
/// '/', '*' or '$', or the key does not fit.
bool make_sim_key(SimKey& out, const char* robot, const char* device) noexcept;

inline constexpr std::int64_t kSimDefaultMaxAgeNs = 500'000'000;

class SimPwmOut final : public PwmChannel {
  public:
    SimPwmOut(Transport& transport, const char* robot, const char* device) noexcept;
    /// Check the key. Publishing needs no subscription, so this is all.
    Status<HalError> open() noexcept;
    [[nodiscard]] bool ready() const noexcept override { return open_; }
    Status<HalError> set(std::uint32_t period_ns, std::uint32_t pulse_ns) noexcept override;

  private:
    Transport& transport_;
    SimKey key_{};
    bool key_ok_;
    bool open_ = false;
};

class SimEncoder final : public Encoder {
  public:
    SimEncoder(Transport& transport, const char* robot, const char* device,
               std::int64_t max_age_ns = kSimDefaultMaxAgeNs) noexcept;
    /// Subscribe to the simulator's samples.
    Status<HalError> open() noexcept;
    [[nodiscard]] bool ready() const noexcept override;
    Result<double, HalError> position_rad() noexcept override;

  private:
    static void on_sample(Span<const std::uint8_t> payload, Span<const std::uint8_t> attachment,
                          void* ctx) noexcept;

    Transport& transport_;
    SimKey key_{};
    bool key_ok_;
    std::int64_t max_age_ns_;
    bool open_ = false;
    mutable pal::Mutex mutex_;
    bool have_ = false;
    std::int64_t rx_ns_ = 0;
    double position_rad_ = 0;
};

class SimImu final : public Imu {
  public:
    SimImu(Transport& transport, const char* robot, const char* device,
           std::int64_t max_age_ns = kSimDefaultMaxAgeNs) noexcept;
    Status<HalError> open() noexcept;
    [[nodiscard]] bool ready() const noexcept override;
    Result<ImuSample, HalError> read() noexcept override;

  private:
    static void on_sample(Span<const std::uint8_t> payload, Span<const std::uint8_t> attachment,
                          void* ctx) noexcept;

    Transport& transport_;
    SimKey key_{};
    bool key_ok_;
    std::int64_t max_age_ns_;
    bool open_ = false;
    mutable pal::Mutex mutex_;
    bool have_ = false;
    std::int64_t rx_ns_ = 0;
    ImuSample sample_{};
};

}  // namespace airoxr::hal
