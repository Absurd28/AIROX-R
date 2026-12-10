// SPDX-License-Identifier: Apache-2.0
// Device layer (HAL): small interfaces for the devices a robot uses, and a
// registry that finds them by name.
//
// AIROX-R has no drivers of its own. Each backend wraps the kernel's own
// driver framework: Zephyr's devicetree APIs (airoxr/hal_zephyr.hpp), the
// Linux character devices and sysfs (airoxr/hal_linux.hpp), or the simulator
// over the bus (airoxr/hal_sim.hpp). Robot code is written against these
// interfaces, so the same code drives a simulated robot and a real one.
//
// Backends are objects the application owns (usually static); nothing here
// allocates. The registry is the grounding entity check: a node names the
// device it needs, and a device that is missing, of another kind or not
// ready is an error, never a guess.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/config.h"
#include "airoxr/result.hpp"
#include "airoxr/span.hpp"

#ifndef CONFIG_AIROXR_HAL_MAX_DEVICES
#define CONFIG_AIROXR_HAL_MAX_DEVICES 16
#endif

namespace airoxr::hal {

enum class HalError : std::uint8_t {
    kNotFound,         ///< No device with that name, or no such file or bus.
    kNotReady,         ///< The device exists but its driver is not ready.
    kWrongKind,        ///< The device is not of the requested kind.
    kInvalidArgument,  ///< Bad name, value or buffer.
    kIo,               ///< The driver reported an error.
    kTimeout,          ///< Nothing arrived in time.
    kUnsupported,      ///< The device cannot do this.
    kFull,             ///< The registry is full.
    kDuplicate,        ///< A device with that name is already registered.
};

const char* to_string(HalError error) noexcept;

enum class DeviceKind : std::uint8_t { kGpio, kPwm, kI2c, kSpi, kUart, kEncoder, kImu };

const char* to_string(DeviceKind kind) noexcept;

/// Base of every device. Not copyable; destroyed only through the concrete type.
class Device {
  public:
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    Device(Device&&) = delete;
    Device& operator=(Device&&) = delete;

    [[nodiscard]] DeviceKind kind() const noexcept { return kind_; }
    /// True when the device can be used now (driver ready, file open).
    [[nodiscard]] virtual bool ready() const noexcept = 0;

  protected:
    explicit Device(DeviceKind kind) noexcept : kind_(kind) {}
    ~Device() = default;

  private:
    DeviceKind kind_;
};

enum class GpioMode : std::uint8_t { kInput, kOutput };

/// One GPIO line. "Active" follows the line's configured polarity.
class GpioPin : public Device {
  public:
    static constexpr DeviceKind kKind = DeviceKind::kGpio;
    virtual Status<HalError> configure(GpioMode mode) noexcept = 0;
    virtual Status<HalError> set(bool active) noexcept = 0;
    virtual Result<bool, HalError> get() noexcept = 0;

  protected:
    GpioPin() noexcept : Device(kKind) {}
    ~GpioPin() = default;

  public:
    GpioPin(const GpioPin&) = delete;
    GpioPin& operator=(const GpioPin&) = delete;
    GpioPin(GpioPin&&) = delete;
    GpioPin& operator=(GpioPin&&) = delete;
};

/// One PWM output.
class PwmChannel : public Device {
  public:
    static constexpr DeviceKind kKind = DeviceKind::kPwm;
    /// Period and pulse width in ns; pulse_ns <= period_ns. A pulse of 0 is off.
    virtual Status<HalError> set(std::uint32_t period_ns, std::uint32_t pulse_ns) noexcept = 0;
    /// Duty cycle in parts per thousand (0..1000) at the given period.
    Status<HalError> set_permille(std::uint32_t period_ns, std::uint32_t permille) noexcept;

  protected:
    PwmChannel() noexcept : Device(kKind) {}
    ~PwmChannel() = default;

  public:
    PwmChannel(const PwmChannel&) = delete;
    PwmChannel& operator=(const PwmChannel&) = delete;
    PwmChannel(PwmChannel&&) = delete;
    PwmChannel& operator=(PwmChannel&&) = delete;
};

/// An I2C bus (controller). Addresses are 7-bit.
class I2cBus : public Device {
  public:
    static constexpr DeviceKind kKind = DeviceKind::kI2c;
    /// Write tx (may be empty), then read rx (may be empty) with a repeated start.
    virtual Status<HalError> write_read(std::uint16_t addr, Span<const std::uint8_t> tx,
                                        Span<std::uint8_t> rx) noexcept = 0;
    /// Read count bytes starting at register reg.
    Status<HalError> read_regs(std::uint16_t addr, std::uint8_t reg,
                               Span<std::uint8_t> out) noexcept;
    Status<HalError> write_reg(std::uint16_t addr, std::uint8_t reg, std::uint8_t value) noexcept;

  protected:
    I2cBus() noexcept : Device(kKind) {}
    ~I2cBus() = default;

  public:
    I2cBus(const I2cBus&) = delete;
    I2cBus& operator=(const I2cBus&) = delete;
    I2cBus(I2cBus&&) = delete;
    I2cBus& operator=(I2cBus&&) = delete;
};

/// One SPI device (a bus plus its chip select). Full duplex: tx and rx may
/// have different lengths; the transfer clocks the longer of the two.
class SpiDevice : public Device {
  public:
    static constexpr DeviceKind kKind = DeviceKind::kSpi;
    virtual Status<HalError> transceive(Span<const std::uint8_t> tx,
                                        Span<std::uint8_t> rx) noexcept = 0;

  protected:
    SpiDevice() noexcept : Device(kKind) {}
    ~SpiDevice() = default;

  public:
    SpiDevice(const SpiDevice&) = delete;
    SpiDevice& operator=(const SpiDevice&) = delete;
    SpiDevice(SpiDevice&&) = delete;
    SpiDevice& operator=(SpiDevice&&) = delete;
};

/// A serial port.
class Uart : public Device {
  public:
    static constexpr DeviceKind kKind = DeviceKind::kUart;
    /// Write all of data (blocking).
    virtual Status<HalError> write(Span<const std::uint8_t> data) noexcept = 0;
    /// Read up to out.size() bytes; returns as soon as at least one byte has
    /// arrived, or kTimeout after timeout_ns with nothing.
    virtual Result<std::size_t, HalError> read(Span<std::uint8_t> out,
                                               std::int64_t timeout_ns) noexcept = 0;

  protected:
    Uart() noexcept : Device(kKind) {}
    ~Uart() = default;

  public:
    Uart(const Uart&) = delete;
    Uart& operator=(const Uart&) = delete;
    Uart(Uart&&) = delete;
    Uart& operator=(Uart&&) = delete;
};

/// A rotary encoder (quadrature decoder or counter), as a shaft angle.
class Encoder : public Device {
  public:
    static constexpr DeviceKind kKind = DeviceKind::kEncoder;
    /// Accumulated shaft angle in radians since start (not wrapped).
    virtual Result<double, HalError> position_rad() noexcept = 0;

  protected:
    Encoder() noexcept : Device(kKind) {}
    ~Encoder() = default;

  public:
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;
    Encoder(Encoder&&) = delete;
    Encoder& operator=(Encoder&&) = delete;
};

struct ImuSample {
    std::array<double, 3> accel{};  ///< m/s^2, sensor frame x, y, z
    std::array<double, 3> gyro{};   ///< rad/s
};

/// An inertial measurement unit (accelerometer plus gyroscope).
class Imu : public Device {
  public:
    static constexpr DeviceKind kKind = DeviceKind::kImu;
    virtual Result<ImuSample, HalError> read() noexcept = 0;

  protected:
    Imu() noexcept : Device(kKind) {}
    ~Imu() = default;

  public:
    Imu(const Imu&) = delete;
    Imu& operator=(const Imu&) = delete;
    Imu(Imu&&) = delete;
    Imu& operator=(Imu&&) = delete;
};

/// Devices by name. Names are copied (up to kNameMax - 1 characters).
class Registry {
  public:
    static constexpr std::size_t kNameMax = 32;
    static constexpr std::size_t kCapacity = CONFIG_AIROXR_HAL_MAX_DEVICES;

    Status<HalError> add(const char* name, Device& device) noexcept;

    /// The device called name, if it exists, is of kind T and is ready.
    template <typename T>
    Result<T*, HalError> find(const char* name) const noexcept {
        auto d = lookup(name, T::kKind);
        if (!d) {
            return make_error(d.error());
        }
        // The kind was checked, and every kind has exactly one interface.
        return static_cast<T*>(d.value());
    }

    [[nodiscard]] std::size_t size() const noexcept { return count_; }

  private:
    Result<Device*, HalError> lookup(const char* name, DeviceKind kind) const noexcept;

    struct Entry {
        std::array<char, kNameMax> name{};
        Device* device = nullptr;
    };
    std::array<Entry, kCapacity> entries_{};
    std::size_t count_ = 0;
};

}  // namespace airoxr::hal
