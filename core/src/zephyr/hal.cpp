// SPDX-License-Identifier: Apache-2.0
// Zephyr device backends: thin wrappers over Zephyr's driver APIs. See
// airoxr/hal_zephyr.hpp.
//
// <stdlib.h> comes before any Zephyr header. zephyr/drivers/sensor.h includes
// it, and Zephyr's toolchain header defines __unused, which made the host's
// <stdlib.h> fail to compile on native_sim with CI's GCC 13 ("declaration
// does not declare anything"). Once included, its guard keeps it out.
#include <stdlib.h>  // NOLINT(modernize-deprecated-headers): must sort before <zephyr/...>
#include <zephyr/kernel.h>

#include <cerrno>

#include "airoxr/hal_zephyr.hpp"

#ifdef CONFIG_I2C
#include <zephyr/drivers/i2c.h>
#endif
#ifdef CONFIG_SERIAL
#include <zephyr/drivers/uart.h>
#endif
#ifdef CONFIG_SENSOR
#include <zephyr/drivers/sensor.h>
#endif

namespace airoxr::hal {

namespace {

[[maybe_unused]] HalError from_rc(int rc) noexcept {
    switch (-rc) {
        case ENODEV:
        case ENOENT:
            return HalError::kNotFound;
        case EINVAL:
            return HalError::kInvalidArgument;
        case ENOTSUP:
        case ENOSYS:
            return HalError::kUnsupported;
        case EBUSY:
        case EAGAIN:
            return HalError::kNotReady;
        case ETIMEDOUT:
            return HalError::kTimeout;
        default:
            return HalError::kIo;
    }
}

[[maybe_unused]] Status<HalError> status(int rc) noexcept {
    if (rc < 0) {
        return make_error(from_rc(rc));
    }
    return Ok{};
}

}  // namespace

#ifdef CONFIG_GPIO
bool ZephyrGpio::ready() const noexcept {
    return gpio_is_ready_dt(&spec_);
}

Status<HalError> ZephyrGpio::configure(GpioMode mode) noexcept {
    if (mode == GpioMode::kInput) {
        return status(gpio_pin_configure_dt(&spec_, GPIO_INPUT));
    }
    // An output starts inactive, so it never powers up "on" by accident. Its
    // input is enabled too, so get() reads the pin's real level (read-back):
    // on the ESP32 an output-only pin always reads 0. A controller that cannot
    // do both gets a plain output.
    const int rc = gpio_pin_configure_dt(&spec_, GPIO_OUTPUT_INACTIVE | GPIO_INPUT);
    if (rc == -ENOTSUP) {
        return status(gpio_pin_configure_dt(&spec_, GPIO_OUTPUT_INACTIVE));
    }
    return status(rc);
}

Status<HalError> ZephyrGpio::set(bool active) noexcept {
    return status(gpio_pin_set_dt(&spec_, active ? 1 : 0));
}

Result<bool, HalError> ZephyrGpio::get() noexcept {
    const int v = gpio_pin_get_dt(&spec_);
    if (v < 0) {
        return make_error(from_rc(v));
    }
    return v != 0;
}
#endif

#ifdef CONFIG_PWM
bool ZephyrPwm::ready() const noexcept {
    return pwm_is_ready_dt(&spec_);
}

Status<HalError> ZephyrPwm::set(std::uint32_t period_ns, std::uint32_t pulse_ns) noexcept {
    if (period_ns == 0 || pulse_ns > period_ns) {
        return make_error(HalError::kInvalidArgument);
    }
    return status(pwm_set_dt(&spec_, period_ns, pulse_ns));
}
#endif

#ifdef CONFIG_I2C
bool ZephyrI2c::ready() const noexcept {
    return bus_ != nullptr && device_is_ready(bus_);
}

Status<HalError> ZephyrI2c::write_read(std::uint16_t addr, Span<const std::uint8_t> tx,
                                       Span<std::uint8_t> rx) noexcept {
    if (addr > 0x7F) {
        return make_error(HalError::kInvalidArgument);
    }
    if (tx.size() > 0 && rx.size() > 0) {
        return status(i2c_write_read(bus_, addr, tx.data(), tx.size(), rx.data(), rx.size()));
    }
    if (tx.size() > 0) {
        return status(i2c_write(bus_, tx.data(), static_cast<std::uint32_t>(tx.size()), addr));
    }
    if (rx.size() > 0) {
        return status(i2c_read(bus_, rx.data(), static_cast<std::uint32_t>(rx.size()), addr));
    }
    return make_error(HalError::kInvalidArgument);
}
#endif

#ifdef CONFIG_SPI
bool ZephyrSpi::ready() const noexcept {
    return spi_is_ready_dt(&spec_);
}

Status<HalError> ZephyrSpi::transceive(Span<const std::uint8_t> tx,
                                       Span<std::uint8_t> rx) noexcept {
    if (tx.size() == 0 && rx.size() == 0) {
        return make_error(HalError::kInvalidArgument);
    }
    // Zephyr clocks the longer of the two buffer sets and pads the other.
    // The driver does not write to tx buffers.
    spi_buf txb{const_cast<std::uint8_t*>(tx.data()),
                tx.size()};  // NOLINT(cppcoreguidelines-pro-type-const-cast)
    spi_buf rxb{rx.data(), rx.size()};
    const spi_buf_set txs{&txb, 1};
    const spi_buf_set rxs{&rxb, 1};
    return status(
        spi_transceive_dt(&spec_, tx.size() > 0 ? &txs : nullptr, rx.size() > 0 ? &rxs : nullptr));
}
#endif

#ifdef CONFIG_SERIAL
bool ZephyrUart::ready() const noexcept {
    return dev_ != nullptr && device_is_ready(dev_);
}

Status<HalError> ZephyrUart::write(Span<const std::uint8_t> data) noexcept {
    for (std::size_t i = 0; i < data.size(); ++i) {
        uart_poll_out(dev_, data.data()[i]);
    }
    return Ok{};
}

Result<std::size_t, HalError> ZephyrUart::read(Span<std::uint8_t> out,
                                               std::int64_t timeout_ns) noexcept {
    if (out.size() == 0 || timeout_ns < 0) {
        return make_error(HalError::kInvalidArgument);
    }
    const std::int64_t deadline = k_uptime_get() * 1'000'000 + timeout_ns;
    std::size_t n = 0;
    while (n < out.size()) {
        unsigned char c = 0;
        const int rc = uart_poll_in(dev_, &c);
        if (rc == 0) {
            out.data()[n++] = c;
            continue;
        }
        if (rc != -1) {
            return make_error(from_rc(rc));
        }
        // Nothing waiting. Return what we have, or wait for the first byte.
        if (n > 0) {
            break;
        }
        if (k_uptime_get() * 1'000'000 >= deadline) {
            return make_error(HalError::kTimeout);
        }
        k_sleep(K_MSEC(1));
    }
    return n;
}
#endif

#ifdef CONFIG_SENSOR
bool ZephyrEncoder::ready() const noexcept {
    return dev_ != nullptr && device_is_ready(dev_);
}

Result<double, HalError> ZephyrEncoder::position_rad() noexcept {
    // Fetch all channels: many drivers assert on a single-channel fetch.
    int rc = sensor_sample_fetch(dev_);
    sensor_value v{};
    if (rc == 0) {
        rc = sensor_channel_get(dev_, SENSOR_CHAN_ROTATION, &v);
    }
    if (rc < 0) {
        return make_error(from_rc(rc));
    }
    const double deg = sensor_value_to_double(&v);
    if (have_last_) {
        // Unwrap: a jump of more than half a turn crossed the 0/360 boundary.
        double d = deg - last_deg_;
        if (d > 180.0) {
            d -= 360.0;
        } else if (d < -180.0) {
            d += 360.0;
        }
        total_deg_ += d;
    } else {
        total_deg_ = deg;
        have_last_ = true;
    }
    last_deg_ = deg;
    constexpr double kPi = 3.14159265358979323846;
    return total_deg_ * kPi / 180.0;
}

bool ZephyrImu::ready() const noexcept {
    return dev_ != nullptr && device_is_ready(dev_);
}

Result<ImuSample, HalError> ZephyrImu::read() noexcept {
    int rc = sensor_sample_fetch(dev_);
    sensor_value a[3]{};
    sensor_value g[3]{};
    if (rc == 0) {
        rc = sensor_channel_get(dev_, SENSOR_CHAN_ACCEL_XYZ, a);
    }
    if (rc == 0) {
        rc = sensor_channel_get(dev_, SENSOR_CHAN_GYRO_XYZ, g);
    }
    if (rc < 0) {
        return make_error(from_rc(rc));
    }
    ImuSample s;
    for (std::size_t i = 0; i < 3; ++i) {
        s.accel[i] = sensor_value_to_double(&a[i]);
        s.gyro[i] = sensor_value_to_double(&g[i]);
    }
    return s;
}
#endif

}  // namespace airoxr::hal
