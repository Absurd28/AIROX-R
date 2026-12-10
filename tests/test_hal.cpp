// SPDX-License-Identifier: Apache-2.0
// Device layer: the registry is an entity check (missing, wrong kind or not
// ready is an error), and the shared helpers compute what they should.
#include <cstring>

#include "airoxr/hal.hpp"
#include "check.hpp"

using namespace airoxr;
using namespace airoxr::hal;

namespace {

class FakePin final : public GpioPin {
  public:
    bool is_ready = true;
    bool level = false;
    [[nodiscard]] bool ready() const noexcept override { return is_ready; }
    Status<HalError> configure(GpioMode) noexcept override { return Ok{}; }
    Status<HalError> set(bool active) noexcept override {
        level = active;
        return Ok{};
    }
    Result<bool, HalError> get() noexcept override { return level; }
};

class FakePwm final : public PwmChannel {
  public:
    std::uint32_t period = 0;
    std::uint32_t pulse = 0;
    [[nodiscard]] bool ready() const noexcept override { return true; }
    Status<HalError> set(std::uint32_t period_ns, std::uint32_t pulse_ns) noexcept override {
        period = period_ns;
        pulse = pulse_ns;
        return Ok{};
    }
};

class FakeI2c final : public I2cBus {
  public:
    std::uint16_t addr = 0;
    std::uint8_t tx[4] = {};
    std::size_t tx_len = 0;
    std::size_t rx_len = 0;
    [[nodiscard]] bool ready() const noexcept override { return true; }
    Status<HalError> write_read(std::uint16_t a, Span<const std::uint8_t> t,
                                Span<std::uint8_t> r) noexcept override {
        addr = a;
        tx_len = t.size();
        rx_len = r.size();
        for (std::size_t i = 0; i < t.size() && i < sizeof tx; ++i) {
            tx[i] = t.data()[i];
        }
        for (std::size_t i = 0; i < r.size(); ++i) {
            r.data()[i] = static_cast<std::uint8_t>(0xA0 + i);
        }
        return Ok{};
    }
};

void test_registry() {
    Registry reg;
    FakePin led;
    FakePin estop;
    FakePwm motor;
    CHECK(reg.add("led", led).has_value());
    CHECK(reg.add("estop", estop).has_value());
    CHECK(reg.add("left_motor", motor).has_value());
    CHECK(reg.size() == 3);

    // Found, with the right interface.
    auto p = reg.find<GpioPin>("led");
    CHECK(p.has_value());
    CHECK(p.has_value() && p.value() == &led);
    auto m = reg.find<PwmChannel>("left_motor");
    CHECK(m.has_value() && m.value() == &motor);

    // Missing, wrong kind, not ready: errors, never a substitute device.
    auto missing = reg.find<PwmChannel>("right_motor");
    CHECK(!missing.has_value() && missing.error() == HalError::kNotFound);
    auto wrong = reg.find<PwmChannel>("led");
    CHECK(!wrong.has_value() && wrong.error() == HalError::kWrongKind);
    estop.is_ready = false;
    auto not_ready = reg.find<GpioPin>("estop");
    CHECK(!not_ready.has_value() && not_ready.error() == HalError::kNotReady);

    // Names: no duplicates, no empty or over-long names.
    auto dup = reg.add("led", estop);
    CHECK(!dup.has_value() && dup.error() == HalError::kDuplicate);
    CHECK(!reg.add("", led).has_value());
    CHECK(!reg.add(nullptr, led).has_value());
    char longname[Registry::kNameMax + 1];
    std::memset(longname, 'x', sizeof longname - 1);
    longname[sizeof longname - 1] = '\0';
    auto too_long = reg.add(longname, led);
    CHECK(!too_long.has_value() && too_long.error() == HalError::kInvalidArgument);
    auto bad_find = reg.find<GpioPin>(nullptr);
    CHECK(!bad_find.has_value() && bad_find.error() == HalError::kInvalidArgument);
    CHECK(reg.size() == 3);
}

void test_registry_full() {
    Registry reg;
    FakePin pin;
    char name[8];
    for (std::size_t i = 0; i < Registry::kCapacity; ++i) {
        name[0] = 'p';
        name[1] = static_cast<char>('a' + (i / 26));
        name[2] = static_cast<char>('a' + (i % 26));
        name[3] = '\0';
        CHECK(reg.add(name, pin).has_value());
    }
    auto full = reg.add("extra", pin);
    CHECK(!full.has_value() && full.error() == HalError::kFull);
}

void test_pwm_permille() {
    FakePwm pwm;
    CHECK(pwm.set_permille(20'000'000, 500).has_value());
    CHECK(pwm.period == 20'000'000);
    CHECK(pwm.pulse == 10'000'000);
    CHECK(pwm.set_permille(20'000'000, 1000).has_value());
    CHECK(pwm.pulse == 20'000'000);
    CHECK(pwm.set_permille(50'000, 0).has_value());
    CHECK(pwm.pulse == 0);
    // Out of range: refused, the output is not touched.
    CHECK(!pwm.set_permille(50'000, 1001).has_value());
    CHECK(!pwm.set_permille(0, 10).has_value());
    CHECK(pwm.pulse == 0 && pwm.period == 50'000);
}

void test_i2c_helpers() {
    FakeI2c bus;
    std::uint8_t out[3] = {};
    CHECK(bus.read_regs(0x68, 0x12, Span<std::uint8_t>(out, 3)).has_value());
    CHECK(bus.addr == 0x68);
    CHECK(bus.tx_len == 1 && bus.tx[0] == 0x12);
    CHECK(bus.rx_len == 3);
    CHECK(out[0] == 0xA0 && out[2] == 0xA2);
    CHECK(bus.write_reg(0x1E, 0x7E, 0xB6).has_value());
    CHECK(bus.addr == 0x1E);
    CHECK(bus.tx_len == 2 && bus.tx[0] == 0x7E && bus.tx[1] == 0xB6);
    CHECK(bus.rx_len == 0);
}

void test_names() {
    CHECK(std::strcmp(to_string(HalError::kNotReady), "not ready") == 0);
    CHECK(std::strcmp(to_string(DeviceKind::kImu), "imu") == 0);
}

}  // namespace

AIROXR_TEST_MAIN(hal) {
    test_registry();
    test_registry_full();
    test_pwm_permille();
    test_i2c_helpers();
    test_names();
    return airoxr::test::finish("test_hal");
}
