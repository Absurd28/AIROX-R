// SPDX-License-Identifier: Apache-2.0
// Linux device backends (host only).
//
// UART runs over a real pseudo-terminal. PWM, the counter encoder and the IIO
// IMU run against a fake sysfs tree in a temporary directory. GPIO, I2C and
// SPI need real character devices, which this machine may not have: their
// request builders are checked here, and the devices themselves on a board.
#include <dirent.h>
#include <fcntl.h>
#include <pty.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "airoxr/hal_linux.hpp"
#include "check.hpp"

using namespace airoxr;
using namespace airoxr::hal;

namespace {

char g_root[128];

void path(char (&out)[256], const char* rel) {
    std::snprintf(out, sizeof out, "%s/%s", g_root, rel);
}

void mkdirs(const char* rel) {
    char p[256];
    path(p, rel);
    for (char* s = p + std::strlen(g_root) + 1; *s != '\0'; ++s) {
        if (*s == '/') {
            *s = '\0';
            ::mkdir(p, 0755);
            *s = '/';
        }
    }
    ::mkdir(p, 0755);
}

void put(const char* rel, const char* text) {
    char p[256];
    path(p, rel);
    FILE* f = std::fopen(p, "w");
    if (f == nullptr) {
        CHECK(!"cannot write fake sysfs file");
        return;
    }
    std::fputs(text, f);
    std::fclose(f);
}

void get(const char* rel, char* out, std::size_t size) {
    char p[256];
    path(p, rel);
    out[0] = '\0';
    FILE* f = std::fopen(p, "r");
    if (f == nullptr) {
        return;
    }
    if (std::fgets(out, static_cast<int>(size), f) == nullptr) {
        out[0] = '\0';
    }
    std::fclose(f);
}

bool near(double a, double b) {
    return std::fabs(a - b) < 1e-9;
}

void test_builders() {
    gpio_v2_line_request req{};
    detail::fill_line_request(req, 17, GpioMode::kOutput, true);
    CHECK(req.num_lines == 1);
    CHECK(req.offsets[0] == 17);
    CHECK(std::strcmp(req.consumer, "airoxr") == 0);
    CHECK((req.config.flags & GPIO_V2_LINE_FLAG_OUTPUT) != 0);
    CHECK((req.config.flags & GPIO_V2_LINE_FLAG_INPUT) == 0);
    CHECK((req.config.flags & GPIO_V2_LINE_FLAG_ACTIVE_LOW) != 0);
    // An output is requested inactive.
    CHECK(req.config.num_attrs == 1);
    CHECK(req.config.attrs[0].attr.id == GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES);
    CHECK(req.config.attrs[0].attr.values == 0);
    CHECK(req.config.attrs[0].mask == 1);

    gpio_v2_line_config cfg{};
    detail::fill_line_config(cfg, GpioMode::kInput, false);
    CHECK(cfg.flags == GPIO_V2_LINE_FLAG_INPUT);
    CHECK(cfg.num_attrs == 0);

    std::array<i2c_msg, 2> msgs{};
    const std::uint8_t reg[1] = {0x75};
    std::uint8_t rx[2] = {};
    CHECK(detail::fill_i2c_msgs(msgs, 0x68, Span<const std::uint8_t>(reg, 1),
                                Span<std::uint8_t>(rx, 2)) == 2);
    CHECK(msgs[0].addr == 0x68 && msgs[0].flags == 0 && msgs[0].len == 1);
    CHECK(msgs[1].addr == 0x68 && msgs[1].flags == I2C_M_RD && msgs[1].len == 2);
    CHECK(msgs[1].buf == rx);
    CHECK(detail::fill_i2c_msgs(msgs, 0x68, Span<const std::uint8_t>(),
                                Span<std::uint8_t>(rx, 2)) == 1);
    CHECK(msgs[0].flags == I2C_M_RD);
    CHECK(detail::fill_i2c_msgs(msgs, 0x68, Span<const std::uint8_t>(), Span<std::uint8_t>()) == 0);

    spi_ioc_transfer x{};
    std::uint8_t a[4] = {};
    std::uint8_t b[4] = {};
    detail::fill_spi_transfer(x, a, b, 4, 1'000'000);
    CHECK(x.len == 4 && x.speed_hz == 1'000'000 && x.bits_per_word == 8);
    CHECK(x.tx_buf == static_cast<__u64>(reinterpret_cast<std::uintptr_t>(a)));
    CHECK(x.rx_buf == static_cast<__u64>(reinterpret_cast<std::uintptr_t>(b)));
}

void test_missing_devices() {
    // No such device: kNotFound, and the device stays unusable.
    LinuxGpio gpio("/dev/airoxr-no-such-gpiochip", 3);
    auto g = gpio.open(GpioMode::kOutput);
    CHECK(!g.has_value() && g.error() == HalError::kNotFound);
    CHECK(!gpio.ready());
    CHECK(!gpio.set(true).has_value());

    LinuxI2c i2c("/dev/airoxr-no-such-i2c");
    CHECK(!i2c.open().has_value());
    CHECK(!i2c.ready());
    LinuxSpi spi("/dev/airoxr-no-such-spidev", 0, 1'000'000);
    CHECK(!spi.open().has_value());
    LinuxUart uart("/dev/airoxr-no-such-tty", 115200);
    CHECK(!uart.open().has_value());
    LinuxUart bad_baud("/dev/null", 12345);
    auto bb = bad_baud.open();
    CHECK(!bb.has_value() && bb.error() == HalError::kInvalidArgument);
}

void test_uart_pty() {
    int master = -1;
    int slave = -1;
    char name[128] = {};
    if (::openpty(&master, &slave, name, nullptr, nullptr) != 0) {
        CHECK(!"openpty failed");
        return;
    }
    LinuxUart uart(name, 115200);
    CHECK(uart.open().has_value());
    CHECK(uart.ready());

    // Nothing sent yet: a short read times out.
    std::uint8_t buf[16] = {};
    auto none = uart.read(Span<std::uint8_t>(buf, sizeof buf), 20'000'000);
    CHECK(!none.has_value() && none.error() == HalError::kTimeout);

    // Peer to us.
    const char ping[] = "ping";
    CHECK(::write(master, ping, 4) == 4);
    auto got = uart.read(Span<std::uint8_t>(buf, sizeof buf), 1'000'000'000);
    CHECK(got.has_value() && got.value() == 4);
    CHECK(std::memcmp(buf, "ping", 4) == 0);

    // Us to peer, raw: no newline translation.
    const std::uint8_t pong[] = {'p', 'o', 'n', 'g', '\n'};
    CHECK(uart.write(Span<const std::uint8_t>(pong, sizeof pong)).has_value());
    char back[16] = {};
    std::size_t n = 0;
    for (int i = 0; i < 100 && n < 5; ++i) {
        const ssize_t r = ::read(master, back + n, sizeof back - n);
        if (r > 0) {
            n += static_cast<std::size_t>(r);
        } else {
            ::usleep(1000);
        }
    }
    CHECK(n == 5);
    CHECK(std::memcmp(back, "pong\n", 5) == 0);
    ::close(slave);
    ::close(master);
}

void test_pwm_sysfs() {
    // Chip 0 with channel 1 not exported yet. A real kernel creates pwm1 when
    // "1" is written to export; the fake tree has it already, so check the
    // backend wrote to the channel and enabled it.
    mkdirs("pwm/pwmchip0/pwm1");
    put("pwm/pwmchip0/export", "");
    put("pwm/pwmchip0/pwm1/period", "0");
    put("pwm/pwmchip0/pwm1/duty_cycle", "0");
    put("pwm/pwmchip0/pwm1/enable", "0");

    char root[256];
    path(root, "pwm");
    LinuxPwm missing(root, 7, 0);
    auto m = missing.open();
    CHECK(!m.has_value() && m.error() == HalError::kNotFound);

    LinuxPwm pwm(root, 0, 1);
    CHECK(!pwm.set(1000, 500).has_value());  // not open yet
    CHECK(pwm.open().has_value());
    CHECK(pwm.ready());
    CHECK(pwm.set_permille(20'000'000, 250).has_value());
    char v[32];
    get("pwm/pwmchip0/pwm1/period", v, sizeof v);
    CHECK(std::strcmp(v, "20000000") == 0);
    get("pwm/pwmchip0/pwm1/duty_cycle", v, sizeof v);
    CHECK(std::strcmp(v, "5000000") == 0);
    get("pwm/pwmchip0/pwm1/enable", v, sizeof v);
    CHECK(std::strcmp(v, "1") == 0);

    // A shorter period than the current pulse: duty first (the kernel would
    // refuse the period otherwise). The end state is the same either way.
    CHECK(pwm.set(1'000'000, 100'000).has_value());
    get("pwm/pwmchip0/pwm1/period", v, sizeof v);
    CHECK(std::strcmp(v, "1000000") == 0);
    get("pwm/pwmchip0/pwm1/duty_cycle", v, sizeof v);
    CHECK(std::strcmp(v, "100000") == 0);
    CHECK(!pwm.set(1000, 2000).has_value());  // pulse longer than period
}

void test_counter_encoder() {
    mkdirs("counter/counter0/count0");
    put("counter/counter0/count0/count", "0\n");
    char p[256];
    path(p, "counter/counter0/count0/count");
    constexpr double kTwoPi = 6.283185307179586;
    LinuxCounterEncoder enc(p, kTwoPi / 1000.0);
    CHECK(enc.open().has_value());
    auto a = enc.position_rad();
    CHECK(a.has_value() && near(a.value(), 0.0));
    put("counter/counter0/count0/count", "2500\n");
    auto b = enc.position_rad();
    CHECK(b.has_value() && near(b.value(), 2.5 * kTwoPi));
    put("counter/counter0/count0/count", "-500\n");
    auto c = enc.position_rad();
    CHECK(c.has_value() && near(c.value(), -0.5 * kTwoPi));

    char missing[256];
    path(missing, "counter/counter9/count0/count");
    LinuxCounterEncoder none(missing, 0.01);
    CHECK(!none.open().has_value());
    CHECK(!none.ready());
}

void test_iio_imu() {
    mkdirs("iio/iio:device0");
    put("iio/iio:device0/in_accel_scale", "0.000598\n");
    put("iio/iio:device0/in_anglvel_scale", "0.000133\n");
    put("iio/iio:device0/in_accel_x_raw", "0\n");
    put("iio/iio:device0/in_accel_y_raw", "-100\n");
    put("iio/iio:device0/in_accel_z_raw", "16400\n");
    put("iio/iio:device0/in_anglvel_x_raw", "10\n");
    put("iio/iio:device0/in_anglvel_y_raw", "0\n");
    put("iio/iio:device0/in_anglvel_z_raw", "-20\n");
    char dir[256];
    path(dir, "iio/iio:device0");
    LinuxIioImu imu(dir);
    CHECK(imu.open().has_value());
    auto s = imu.read();
    CHECK(s.has_value());
    if (s.has_value()) {
        CHECK(near(s.value().accel[0], 0.0));
        CHECK(near(s.value().accel[1], -100 * 0.000598));
        CHECK(near(s.value().accel[2], 16400 * 0.000598));
        CHECK(near(s.value().gyro[0], 10 * 0.000133));
        CHECK(near(s.value().gyro[2], -20 * 0.000133));
    }
    // A device without the scales is not an IMU we can read.
    mkdirs("iio/iio:device1");
    path(dir, "iio/iio:device1");
    LinuxIioImu other(dir);
    CHECK(!other.open().has_value());
    CHECK(!other.ready());
}

void remove_tree(const char* p) {
    DIR* d = ::opendir(p);
    if (d == nullptr) {
        ::unlink(p);
        return;
    }
    while (dirent* e = ::readdir(d)) {
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) {
            continue;
        }
        char child[512];
        std::snprintf(child, sizeof child, "%s/%s", p, e->d_name);
        remove_tree(child);
    }
    ::closedir(d);
    ::rmdir(p);
}

}  // namespace

AIROXR_TEST_MAIN(hal_linux) {
    std::snprintf(g_root, sizeof g_root, "/tmp/airoxr-hal-XXXXXX");
    if (::mkdtemp(g_root) == nullptr) {
        CHECK(!"mkdtemp failed");
        return airoxr::test::finish("test_hal_linux");
    }
    test_builders();
    test_missing_devices();
    test_uart_pty();
    test_pwm_sysfs();
    test_counter_encoder();
    test_iio_imu();
    remove_tree(g_root);
    return airoxr::test::finish("test_hal_linux");
}
