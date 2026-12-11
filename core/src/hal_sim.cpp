// SPDX-License-Identifier: Apache-2.0
// Simulator device backend. See airoxr/hal_sim.hpp.
#include "airoxr/hal_sim.hpp"

#include <array>
#include <cstring>

#include "airoxr/cdr.hpp"
#include "airoxr_msgs/msg/sim_encoder.hpp"
#include "airoxr_msgs/msg/sim_imu.hpp"
#include "airoxr_msgs/msg/sim_pwm.hpp"

namespace airoxr::hal {

namespace {

bool valid_chunk(const char* name) noexcept {
    if (name == nullptr || std::strlen(name) == 0) {
        return false;
    }
    return std::strpbrk(name, "/*$#?") == nullptr;
}

bool append(SimKey& out, std::size_t& len, const char* text) noexcept {
    const std::size_t n = std::strlen(text);
    if (len + n >= out.size()) {
        return false;
    }
    std::memcpy(&out.at(len), text, n);
    len += n;
    out.at(len) = '\0';
    return true;
}

HalError from_transport(TransportError e) noexcept {
    switch (e) {
        case TransportError::kNotOpen:
            return HalError::kNotReady;
        case TransportError::kBadKey:
        case TransportError::kTooLarge:
            return HalError::kInvalidArgument;
        case TransportError::kFull:
        case TransportError::kBackend:
            break;
    }
    return HalError::kIo;
}

bool fresh(bool have, std::int64_t rx_ns, std::int64_t max_age_ns) noexcept {
    return have && pal::monotonic_ns() - rx_ns <= max_age_ns;
}

}  // namespace

bool make_sim_key(SimKey& out, const char* robot, const char* device) noexcept {
    out.at(0) = '\0';
    if (!valid_chunk(robot) || !valid_chunk(device)) {
        return false;
    }
    std::size_t len = 0;
    const bool ok = append(out, len, "airoxr/sim/") && append(out, len, robot) &&
                    append(out, len, "/") && append(out, len, device);
    if (!ok) {
        out.at(0) = '\0';
    }
    return ok;
}

// ---------------------------------------------------------------------------
// PWM output
// ---------------------------------------------------------------------------
SimPwmOut::SimPwmOut(Transport& transport, const char* robot, const char* device) noexcept
    : transport_(transport), key_ok_(make_sim_key(key_, robot, device)) {}

Status<HalError> SimPwmOut::open() noexcept {
    if (!key_ok_) {
        return make_error(HalError::kInvalidArgument);
    }
    open_ = true;
    return Ok{};
}

Status<HalError> SimPwmOut::set(std::uint32_t period_ns, std::uint32_t pulse_ns) noexcept {
    if (!open_) {
        return make_error(HalError::kNotReady);
    }
    if (period_ns == 0 || pulse_ns > period_ns) {
        return make_error(HalError::kInvalidArgument);
    }
    airoxr_msgs::msg::SimPwm msg;
    msg.period_ns = period_ns;
    msg.pulse_ns = pulse_ns;
    std::array<std::uint8_t, 32> buf{};
    const auto size = serialize(msg, buf.data(), buf.size());
    if (!size) {
        return make_error(HalError::kIo);
    }
    const auto r =
        transport_.publish(key_.data(), Span<const std::uint8_t>(buf.data(), size.value()),
                           Span<const std::uint8_t>());
    if (!r) {
        return make_error(from_transport(r.error()));
    }
    return Ok{};
}

// ---------------------------------------------------------------------------
// Encoder input
// ---------------------------------------------------------------------------
SimEncoder::SimEncoder(Transport& transport, const char* robot, const char* device,
                       std::int64_t max_age_ns) noexcept
    : transport_(transport), key_ok_(make_sim_key(key_, robot, device)), max_age_ns_(max_age_ns) {}

Status<HalError> SimEncoder::open() noexcept {
    if (!key_ok_ || max_age_ns_ <= 0) {
        return make_error(HalError::kInvalidArgument);
    }
    if (open_) {
        return Ok{};
    }
    const auto r = transport_.subscribe(key_.data(), &SimEncoder::on_sample, this);
    if (!r) {
        return make_error(from_transport(r.error()));
    }
    open_ = true;
    return Ok{};
}

void SimEncoder::on_sample(Span<const std::uint8_t> payload,
                           Span<const std::uint8_t> /*attachment*/, void* ctx) noexcept {
    auto* self = static_cast<SimEncoder*>(ctx);
    airoxr_msgs::msg::SimEncoder msg;
    if (!deserialize(payload.data(), payload.size(), msg)) {
        return;  // not a SimEncoder: ignore it rather than guess
    }
    const pal::LockGuard lock(self->mutex_);
    self->position_rad_ = msg.position_rad;
    self->rx_ns_ = pal::monotonic_ns();
    self->have_ = true;
}

bool SimEncoder::ready() const noexcept {
    const pal::LockGuard lock(mutex_);
    return open_ && fresh(have_, rx_ns_, max_age_ns_);
}

Result<double, HalError> SimEncoder::position_rad() noexcept {
    const pal::LockGuard lock(mutex_);
    if (!open_ || !have_) {
        return make_error(HalError::kNotReady);
    }
    if (!fresh(have_, rx_ns_, max_age_ns_)) {
        return make_error(HalError::kTimeout);
    }
    return position_rad_;
}

// ---------------------------------------------------------------------------
// IMU input
// ---------------------------------------------------------------------------
SimImu::SimImu(Transport& transport, const char* robot, const char* device,
               std::int64_t max_age_ns) noexcept
    : transport_(transport), key_ok_(make_sim_key(key_, robot, device)), max_age_ns_(max_age_ns) {}

Status<HalError> SimImu::open() noexcept {
    if (!key_ok_ || max_age_ns_ <= 0) {
        return make_error(HalError::kInvalidArgument);
    }
    if (open_) {
        return Ok{};
    }
    const auto r = transport_.subscribe(key_.data(), &SimImu::on_sample, this);
    if (!r) {
        return make_error(from_transport(r.error()));
    }
    open_ = true;
    return Ok{};
}

void SimImu::on_sample(Span<const std::uint8_t> payload, Span<const std::uint8_t> /*attachment*/,
                       void* ctx) noexcept {
    auto* self = static_cast<SimImu*>(ctx);
    airoxr_msgs::msg::SimImu msg;
    if (!deserialize(payload.data(), payload.size(), msg)) {
        return;
    }
    ImuSample s;
    for (std::size_t i = 0; i < 3; ++i) {
        s.accel.at(i) = msg.accel.at(i);
        s.gyro.at(i) = msg.gyro.at(i);
    }
    const pal::LockGuard lock(self->mutex_);
    self->sample_ = s;
    self->rx_ns_ = pal::monotonic_ns();
    self->have_ = true;
}

bool SimImu::ready() const noexcept {
    const pal::LockGuard lock(mutex_);
    return open_ && fresh(have_, rx_ns_, max_age_ns_);
}

Result<ImuSample, HalError> SimImu::read() noexcept {
    const pal::LockGuard lock(mutex_);
    if (!open_ || !have_) {
        return make_error(HalError::kNotReady);
    }
    if (!fresh(have_, rx_ns_, max_age_ns_)) {
        return make_error(HalError::kTimeout);
    }
    return sample_;
}

}  // namespace airoxr::hal
