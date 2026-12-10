// SPDX-License-Identifier: Apache-2.0
// Linux device backends. Each wraps one interface the Linux kernel already
// provides, so AIROX-R needs no kernel module and no driver of its own:
//
//   LinuxGpio            GPIO character device v2 (/dev/gpiochipN), as libgpiod uses
//   LinuxPwm             sysfs PWM (/sys/class/pwm/pwmchipN/pwmM)
//   LinuxI2c             I2C character device (/dev/i2c-N, I2C_RDWR)
//   LinuxSpi             spidev (/dev/spidevB.C, SPI_IOC_MESSAGE)
//   LinuxUart            a tty (termios, raw mode)
//   LinuxCounterEncoder  the counter subsystem (/sys/bus/counter/devices/counterN/countM/count)
//   LinuxIioImu          IIO sysfs (in_accel_*_raw, in_anglvel_*_raw and their scales)
//
// Paths are parameters, so the sysfs backends can be tested against a fake
// tree and a board's mapping lives in its configuration, not in the code.
// Each device is unusable (ready() is false) until open() succeeds.
#pragma once

#include <linux/gpio.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <linux/spi/spidev.h>

#include <array>
#include <cstddef>
#include <cstdint>

#include "airoxr/hal.hpp"

namespace airoxr::hal {

inline constexpr std::size_t kLinuxPathMax = 160;
/// A device or sysfs path, NUL-terminated.
using LinuxPath = std::array<char, kLinuxPathMax>;

class LinuxGpio final : public GpioPin {
  public:
    /// Line `offset` of the chip at chip_path (for example "/dev/gpiochip0").
    LinuxGpio(const char* chip_path, std::uint32_t offset, bool active_low = false) noexcept;
    ~LinuxGpio();
    LinuxGpio(const LinuxGpio&) = delete;
    LinuxGpio& operator=(const LinuxGpio&) = delete;
    LinuxGpio(LinuxGpio&&) = delete;
    LinuxGpio& operator=(LinuxGpio&&) = delete;

    /// Request the line from the kernel in the given direction.
    Status<HalError> open(GpioMode mode) noexcept;
    [[nodiscard]] bool ready() const noexcept override { return line_fd_ >= 0; }
    Status<HalError> configure(GpioMode mode) noexcept override;
    Status<HalError> set(bool active) noexcept override;
    Result<bool, HalError> get() noexcept override;

  private:
    LinuxPath chip_path_{};
    std::uint32_t offset_;
    bool active_low_;
    int line_fd_ = -1;
};

class LinuxPwm final : public PwmChannel {
  public:
    /// Channel `channel` of pwmchip `chip` under sysfs_root ("/sys/class/pwm").
    LinuxPwm(const char* sysfs_root, unsigned chip, unsigned channel) noexcept;

    /// Export the channel if needed. kNotFound if the chip does not exist.
    Status<HalError> open() noexcept;
    [[nodiscard]] bool ready() const noexcept override { return open_; }
    Status<HalError> set(std::uint32_t period_ns, std::uint32_t pulse_ns) noexcept override;

  private:
    Status<HalError> write_attr(const char* attr, std::uint64_t value) noexcept;

    LinuxPath chip_dir_{};
    LinuxPath channel_dir_{};
    unsigned channel_;
    bool open_ = false;
    bool enabled_ = false;
    std::uint32_t pulse_ns_ = 0;
};

class LinuxI2c final : public I2cBus {
  public:
    explicit LinuxI2c(const char* dev_path) noexcept;
    ~LinuxI2c();
    LinuxI2c(const LinuxI2c&) = delete;
    LinuxI2c& operator=(const LinuxI2c&) = delete;
    LinuxI2c(LinuxI2c&&) = delete;
    LinuxI2c& operator=(LinuxI2c&&) = delete;

    Status<HalError> open() noexcept;
    [[nodiscard]] bool ready() const noexcept override { return fd_ >= 0; }
    Status<HalError> write_read(std::uint16_t addr, Span<const std::uint8_t> tx,
                                Span<std::uint8_t> rx) noexcept override;

  private:
    LinuxPath path_{};
    int fd_ = -1;
};

class LinuxSpi final : public SpiDevice {
  public:
    /// Longest transfer, in bytes (tx and rx are padded to the same length).
    static constexpr std::size_t kMaxTransfer = 256;

    LinuxSpi(const char* dev_path, std::uint8_t mode, std::uint32_t speed_hz) noexcept;
    ~LinuxSpi();
    LinuxSpi(const LinuxSpi&) = delete;
    LinuxSpi& operator=(const LinuxSpi&) = delete;
    LinuxSpi(LinuxSpi&&) = delete;
    LinuxSpi& operator=(LinuxSpi&&) = delete;

    Status<HalError> open() noexcept;
    [[nodiscard]] bool ready() const noexcept override { return fd_ >= 0; }
    Status<HalError> transceive(Span<const std::uint8_t> tx,
                                Span<std::uint8_t> rx) noexcept override;

  private:
    LinuxPath path_{};
    std::uint8_t mode_;
    std::uint32_t speed_hz_;
    int fd_ = -1;
};

class LinuxUart final : public Uart {
  public:
    LinuxUart(const char* dev_path, std::uint32_t baud) noexcept;
    ~LinuxUart();
    LinuxUart(const LinuxUart&) = delete;
    LinuxUart& operator=(const LinuxUart&) = delete;
    LinuxUart(LinuxUart&&) = delete;
    LinuxUart& operator=(LinuxUart&&) = delete;

    /// Open in raw mode (8N1, no echo, no line editing). kInvalidArgument for
    /// a baud rate termios does not know.
    Status<HalError> open() noexcept;
    [[nodiscard]] bool ready() const noexcept override { return fd_ >= 0; }
    Status<HalError> write(Span<const std::uint8_t> data) noexcept override;
    Result<std::size_t, HalError> read(Span<std::uint8_t> out,
                                       std::int64_t timeout_ns) noexcept override;

  private:
    LinuxPath path_{};
    std::uint32_t baud_;
    int fd_ = -1;
};

class LinuxCounterEncoder final : public Encoder {
  public:
    /// count_path: a counter's count file; rad_per_count: 2*pi / counts per revolution.
    LinuxCounterEncoder(const char* count_path, double rad_per_count) noexcept;

    Status<HalError> open() noexcept;
    [[nodiscard]] bool ready() const noexcept override { return open_; }
    Result<double, HalError> position_rad() noexcept override;

  private:
    LinuxPath path_{};
    double rad_per_count_;
    bool open_ = false;
};

class LinuxIioImu final : public Imu {
  public:
    /// device_dir: an IIO device directory such as /sys/bus/iio/devices/iio:device0.
    explicit LinuxIioImu(const char* device_dir) noexcept;

    /// Check the channels exist and read the scales.
    Status<HalError> open() noexcept;
    [[nodiscard]] bool ready() const noexcept override { return open_; }
    Result<ImuSample, HalError> read() noexcept override;

  private:
    LinuxPath dir_{};
    double accel_scale_ = 0;
    double gyro_scale_ = 0;
    bool open_ = false;
};

/// Request builders, separate so they can be tested without the hardware.
namespace detail {

void fill_line_request(gpio_v2_line_request& req, std::uint32_t offset, GpioMode mode,
                       bool active_low) noexcept;
void fill_line_config(gpio_v2_line_config& cfg, GpioMode mode, bool active_low) noexcept;
/// Fill msgs for a write and/or read; returns the number of messages (0 if
/// both buffers are empty).
std::size_t fill_i2c_msgs(std::array<i2c_msg, 2>& msgs, std::uint16_t addr,
                          Span<const std::uint8_t> tx, Span<std::uint8_t> rx) noexcept;
void fill_spi_transfer(spi_ioc_transfer& xfer, const std::uint8_t* tx, std::uint8_t* rx,
                       std::size_t len, std::uint32_t speed_hz) noexcept;

}  // namespace detail

}  // namespace airoxr::hal
