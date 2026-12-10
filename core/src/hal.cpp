// SPDX-License-Identifier: Apache-2.0
#include "airoxr/hal.hpp"

#include <array>
#include <cstring>

namespace airoxr::hal {

const char* to_string(HalError error) noexcept {
    switch (error) {
        case HalError::kNotFound:
            return "not found";
        case HalError::kNotReady:
            return "not ready";
        case HalError::kWrongKind:
            return "wrong kind";
        case HalError::kInvalidArgument:
            return "invalid argument";
        case HalError::kIo:
            return "I/O error";
        case HalError::kTimeout:
            return "timeout";
        case HalError::kUnsupported:
            return "unsupported";
        case HalError::kFull:
            return "full";
        case HalError::kDuplicate:
            return "duplicate";
    }
    return "unknown";
}

const char* to_string(DeviceKind kind) noexcept {
    switch (kind) {
        case DeviceKind::kGpio:
            return "gpio";
        case DeviceKind::kPwm:
            return "pwm";
        case DeviceKind::kI2c:
            return "i2c";
        case DeviceKind::kSpi:
            return "spi";
        case DeviceKind::kUart:
            return "uart";
        case DeviceKind::kEncoder:
            return "encoder";
        case DeviceKind::kImu:
            return "imu";
    }
    return "unknown";
}

Status<HalError> PwmChannel::set_permille(std::uint32_t period_ns,
                                          std::uint32_t permille) noexcept {
    if (permille > 1000 || period_ns == 0) {
        return make_error(HalError::kInvalidArgument);
    }
    const auto pulse =
        static_cast<std::uint32_t>((static_cast<std::uint64_t>(period_ns) * permille) / 1000U);
    return set(period_ns, pulse);
}

// The register-map convention of every I2C sensor: device address, then register.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Status<HalError> I2cBus::read_regs(std::uint16_t addr, std::uint8_t reg,
                                   Span<std::uint8_t> out) noexcept {
    const std::array<std::uint8_t, 1> tx{reg};
    return write_read(addr, Span<const std::uint8_t>(tx), out);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Status<HalError> I2cBus::write_reg(std::uint16_t addr, std::uint8_t reg,
                                   std::uint8_t value) noexcept {
    const std::array<std::uint8_t, 2> tx{reg, value};
    return write_read(addr, Span<const std::uint8_t>(tx), Span<std::uint8_t>());
}

namespace {

bool valid_name(const char* name) noexcept {
    if (name == nullptr) {
        return false;
    }
    const std::size_t n = std::strlen(name);
    return n > 0 && n < Registry::kNameMax;
}

}  // namespace

Status<HalError> Registry::add(const char* name, Device& device) noexcept {
    if (!valid_name(name)) {
        return make_error(HalError::kInvalidArgument);
    }
    for (std::size_t i = 0; i < count_; ++i) {
        if (std::strcmp(entries_.at(i).name.data(), name) == 0) {
            return make_error(HalError::kDuplicate);
        }
    }
    if (count_ == kCapacity) {
        return make_error(HalError::kFull);
    }
    Entry& e = entries_.at(count_);
    std::memcpy(e.name.data(), name, std::strlen(name) + 1);
    e.device = &device;
    ++count_;
    return Ok{};
}

Result<Device*, HalError> Registry::lookup(const char* name, DeviceKind kind) const noexcept {
    if (!valid_name(name)) {
        return make_error(HalError::kInvalidArgument);
    }
    for (std::size_t i = 0; i < count_; ++i) {
        const Entry& e = entries_.at(i);
        if (std::strcmp(e.name.data(), name) != 0) {
            continue;
        }
        if (e.device->kind() != kind) {
            return make_error(HalError::kWrongKind);
        }
        if (!e.device->ready()) {
            return make_error(HalError::kNotReady);
        }
        return e.device;
    }
    return make_error(HalError::kNotFound);
}

}  // namespace airoxr::hal
