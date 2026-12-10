// SPDX-License-Identifier: Apache-2.0
// The Zephyr device backends against Zephyr's own emulators. Each test drives
// a device through AIROX-R's interface and checks, through the emulator's
// back door, that the hardware side saw exactly that.
//
// The C++ library comes first: Zephyr's toolchain header defines __unused as
// an attribute, and with CI's host GCC 13 a standard header included after it
// failed to compile ("declaration does not declare anything").
#include <cmath>
#include <cstring>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/emul_sensor.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/drivers/pwm/pwm_fake.h>
#include <zephyr/drivers/serial/uart_emul.h>
#include <zephyr/fff.h>
#include <zephyr/ztest.h>

#include "airoxr/hal.hpp"
#include "airoxr/hal_zephyr.hpp"

DEFINE_FFF_GLOBALS;

using namespace airoxr;
using namespace airoxr::hal;

namespace {

const gpio_dt_spec kOut = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), out_gpios);
const gpio_dt_spec kIn = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), in_gpios);
const pwm_dt_spec kPwm = PWM_DT_SPEC_GET(DT_PATH(zephyr_user));
const ::device* const kI2c0 = DEVICE_DT_GET(DT_NODELABEL(i2c0));
const ::device* const kUart = DEVICE_DT_GET(DT_NODELABEL(euart0));
const ::device* const kBmi = DEVICE_DT_GET(DT_NODELABEL(bmi_i2c));
const emul* const kBmiEmul = EMUL_DT_GET(DT_NODELABEL(bmi_i2c));

// value = q * 2^shift / 2^31
q31_t to_q31(double value, int shift) {
    return static_cast<q31_t>(std::lround(value / std::ldexp(1.0, shift) * 2147483648.0));
}

}  // namespace

ZTEST(airoxr_hal, test_gpio) {
    ZephyrGpio out(kOut);
    ZephyrGpio in(kIn);
    zassert_true(out.ready());
    zassert_true(out.configure(GpioMode::kOutput).has_value());
    // Configured as output: starts inactive.
    zassert_equal(gpio_emul_output_get(kOut.port, kOut.pin), 0);
    zassert_true(out.set(true).has_value());
    zassert_equal(gpio_emul_output_get(kOut.port, kOut.pin), 1);
    zassert_true(out.set(false).has_value());
    zassert_equal(gpio_emul_output_get(kOut.port, kOut.pin), 0);

    // Active-low input: a low line reads as active.
    zassert_true(in.configure(GpioMode::kInput).has_value());
    zassert_ok(gpio_emul_input_set(kIn.port, kIn.pin, 0));
    auto v = in.get();
    zassert_true(v.has_value() && v.value());
    zassert_ok(gpio_emul_input_set(kIn.port, kIn.pin, 1));
    v = in.get();
    zassert_true(v.has_value() && !v.value());
}

ZTEST(airoxr_hal, test_pwm) {
    ZephyrPwm pwm(kPwm);
    zassert_true(pwm.ready());
    RESET_FAKE(fake_pwm_set_cycles);
    // 20 ms period, 25 %: at 10 MHz that is 200000 and 50000 cycles.
    zassert_true(pwm.set_permille(20'000'000, 250).has_value());
    zassert_equal(fake_pwm_set_cycles_fake.call_count, 1);
    zassert_equal(fake_pwm_set_cycles_fake.arg1_val, 1);  // channel
    zassert_equal(fake_pwm_set_cycles_fake.arg2_val, 200000);
    zassert_equal(fake_pwm_set_cycles_fake.arg3_val, 50000);
    // A pulse longer than the period never reaches the driver.
    zassert_false(pwm.set(1000, 2000).has_value());
    zassert_equal(fake_pwm_set_cycles_fake.call_count, 1);
}

ZTEST(airoxr_hal, test_uart) {
    ZephyrUart uart(kUart);
    zassert_true(uart.ready());
    uart_emul_flush_rx_data(kUart);
    uart_emul_flush_tx_data(kUart);

    const std::uint8_t hello[] = {'h', 'e', 'l', 'l', 'o'};
    zassert_true(uart.write(Span<const std::uint8_t>(hello, sizeof hello)).has_value());
    std::uint8_t tx[16] = {};
    zassert_equal(uart_emul_get_tx_data(kUart, tx, sizeof tx), 5);
    zassert_mem_equal(tx, "hello", 5);

    std::uint8_t buf[16] = {};
    auto none = uart.read(Span<std::uint8_t>(buf, sizeof buf), 20'000'000);
    zassert_true(!none.has_value() && none.error() == HalError::kTimeout);

    const std::uint8_t abc[] = {'a', 'b', 'c'};
    zassert_equal(uart_emul_put_rx_data(kUart, abc, sizeof abc), 3);
    auto got = uart.read(Span<std::uint8_t>(buf, sizeof buf), 100'000'000);
    zassert_true(got.has_value());
    zassert_equal(got.value(), 3);
    zassert_mem_equal(buf, "abc", 3);
}

ZTEST(airoxr_hal, test_i2c) {
    ZephyrI2c bus(kI2c0);
    zassert_true(bus.ready());
    std::uint8_t id = 0;
    zassert_true(bus.read_regs(0x68, 0x00, Span<std::uint8_t>(&id, 1)).has_value());
    zassert_equal(id, 0xD1, "BMI160 chip id");
    // Nothing answers at 0x50: an error, not made-up data.
    std::uint8_t x = 0;
    zassert_false(bus.read_regs(0x50, 0x00, Span<std::uint8_t>(&x, 1)).has_value());
    zassert_false(bus.read_regs(0x80, 0x00, Span<std::uint8_t>(&x, 1)).has_value());
}

ZTEST(airoxr_hal, test_imu) {
    ZephyrImu imu(kBmi);
    zassert_true(imu.ready());
    const q31_t az = to_q31(9.80665, 5);
    const q31_t gx = to_q31(1.0, 6);
    zassert_ok(emul_sensor_backend_set_channel(kBmiEmul, {SENSOR_CHAN_ACCEL_Z, 0}, &az, 5));
    zassert_ok(emul_sensor_backend_set_channel(kBmiEmul, {SENSOR_CHAN_GYRO_X, 0}, &gx, 6));
    auto s = imu.read();
    zassert_true(s.has_value());
    zassert_within(s.value().accel[2], 9.80665, 0.05);
    zassert_within(s.value().gyro[0], 1.0, 0.01);
}

ZTEST(airoxr_hal, test_entity_check) {
    // The registry hands out only devices that exist, match and are ready.
    static ZephyrGpio out(kOut);
    static ZephyrImu imu(kBmi);
    static ZephyrI2c nobus(nullptr);
    static ZephyrEncoder enc(kBmi);  // a sensor without a rotation channel
    static Registry reg;
    zassert_true(reg.add("led", out).has_value());
    zassert_true(reg.add("imu", imu).has_value());
    zassert_true(reg.add("aux_bus", nobus).has_value());
    zassert_true(reg.add("left_wheel", enc).has_value());
    zassert_true(reg.find<GpioPin>("led").has_value());
    zassert_true(reg.find<Imu>("imu").has_value());
    auto missing = reg.find<Imu>("imu2");
    zassert_true(!missing.has_value() && missing.error() == HalError::kNotFound);
    auto not_ready = reg.find<I2cBus>("aux_bus");
    zassert_true(!not_ready.has_value() && not_ready.error() == HalError::kNotReady);
    auto wrong = reg.find<PwmChannel>("led");
    zassert_true(!wrong.has_value() && wrong.error() == HalError::kWrongKind);
    // The BMI160 has no rotation channel: reading it as an encoder fails.
    auto e = reg.find<Encoder>("left_wheel");
    zassert_true(e.has_value());
    zassert_false(e.value()->position_rad().has_value());
}

ZTEST_SUITE(airoxr_hal, NULL, NULL, NULL, NULL, NULL);
