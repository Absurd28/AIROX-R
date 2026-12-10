// SPDX-License-Identifier: Apache-2.0
// Zephyr device backends. Each wraps Zephyr's own driver API for a devicetree
// node, so any board Zephyr supports works without a driver of ours:
//
//   ZephyrGpio     gpio_dt_spec   (CONFIG_GPIO)
//   ZephyrPwm      pwm_dt_spec    (CONFIG_PWM)
//   ZephyrI2c      an I2C bus     (CONFIG_I2C)
//   ZephyrSpi      spi_dt_spec    (CONFIG_SPI)
//   ZephyrUart     a UART, polled (CONFIG_SERIAL)
//   ZephyrEncoder  a sensor with SENSOR_CHAN_ROTATION, such as a QDEC (CONFIG_SENSOR)
//   ZephyrImu      a sensor with SENSOR_CHAN_ACCEL_XYZ and GYRO_XYZ (CONFIG_SENSOR)
//
// ready() is the devicetree entity check: the node exists (or the build
// would fail) and its driver initialised (device_is_ready).
#pragma once

#ifdef __ZEPHYR__

#include <zephyr/device.h>

#include "airoxr/hal.hpp"

#ifdef CONFIG_GPIO
#include <zephyr/drivers/gpio.h>
#endif
#ifdef CONFIG_PWM
#include <zephyr/drivers/pwm.h>
#endif
#ifdef CONFIG_SPI
#include <zephyr/drivers/spi.h>
#endif

namespace airoxr::hal {

#ifdef CONFIG_GPIO
class ZephyrGpio final : public GpioPin {
  public:
    explicit ZephyrGpio(const gpio_dt_spec& spec) noexcept : spec_(spec) {}
    [[nodiscard]] bool ready() const noexcept override;
    Status<HalError> configure(GpioMode mode) noexcept override;
    Status<HalError> set(bool active) noexcept override;
    Result<bool, HalError> get() noexcept override;

  private:
    gpio_dt_spec spec_;
};
#endif

#ifdef CONFIG_PWM
class ZephyrPwm final : public PwmChannel {
  public:
    explicit ZephyrPwm(const pwm_dt_spec& spec) noexcept : spec_(spec) {}
    [[nodiscard]] bool ready() const noexcept override;
    Status<HalError> set(std::uint32_t period_ns, std::uint32_t pulse_ns) noexcept override;

  private:
    pwm_dt_spec spec_;
};
#endif

#ifdef CONFIG_I2C
class ZephyrI2c final : public I2cBus {
  public:
    explicit ZephyrI2c(const ::device* bus) noexcept : bus_(bus) {}
    [[nodiscard]] bool ready() const noexcept override;
    Status<HalError> write_read(std::uint16_t addr, Span<const std::uint8_t> tx,
                                Span<std::uint8_t> rx) noexcept override;

  private:
    const ::device* bus_;
};
#endif

#ifdef CONFIG_SPI
class ZephyrSpi final : public SpiDevice {
  public:
    explicit ZephyrSpi(const spi_dt_spec& spec) noexcept : spec_(spec) {}
    [[nodiscard]] bool ready() const noexcept override;
    Status<HalError> transceive(Span<const std::uint8_t> tx,
                                Span<std::uint8_t> rx) noexcept override;

  private:
    spi_dt_spec spec_;
};
#endif

#ifdef CONFIG_SERIAL
class ZephyrUart final : public Uart {
  public:
    explicit ZephyrUart(const ::device* dev) noexcept : dev_(dev) {}
    [[nodiscard]] bool ready() const noexcept override;
    Status<HalError> write(Span<const std::uint8_t> data) noexcept override;
    Result<std::size_t, HalError> read(Span<std::uint8_t> out,
                                       std::int64_t timeout_ns) noexcept override;

  private:
    const ::device* dev_;
};
#endif

#ifdef CONFIG_SENSOR
class ZephyrEncoder final : public Encoder {
  public:
    /// dev: a sensor that reports SENSOR_CHAN_ROTATION in degrees within one
    /// turn (Zephyr's QDEC drivers). Turns are counted here by unwrapping.
    explicit ZephyrEncoder(const ::device* dev) noexcept : dev_(dev) {}
    [[nodiscard]] bool ready() const noexcept override;
    Result<double, HalError> position_rad() noexcept override;

  private:
    const ::device* dev_;
    bool have_last_ = false;
    double last_deg_ = 0;
    double total_deg_ = 0;
};

class ZephyrImu final : public Imu {
  public:
    explicit ZephyrImu(const ::device* dev) noexcept : dev_(dev) {}
    [[nodiscard]] bool ready() const noexcept override;
    Result<ImuSample, HalError> read() noexcept override;

  private:
    const ::device* dev_;
};
#endif

}  // namespace airoxr::hal

#endif  // __ZEPHYR__
