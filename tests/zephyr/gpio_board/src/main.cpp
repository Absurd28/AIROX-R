// SPDX-License-Identifier: Apache-2.0
// Core's ZephyrGpio on the board's own GPIO controller: an output starts
// inactive, and what is set is what the pin reads back. The broker's
// read-back of an actuator (an LED, an enable line) depends on this.
//
// <stdlib.h> comes before any Zephyr header: see core/src/zephyr/hal.cpp.
#include <stdlib.h>  // NOLINT(modernize-deprecated-headers)
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/ztest.h>

#include "airoxr/hal.hpp"
#include "airoxr/hal_zephyr.hpp"

using namespace airoxr::hal;

namespace {
const gpio_dt_spec kOut = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), out_gpios);
}  // namespace

ZTEST(airoxr_gpio_board, test_output_read_back) {
#ifdef CONFIG_ESPRESSIF_QEMU_TARGET
    // Espressif's QEMU (esp-develop-9.2.2-20261109) does not model the ESP32-S3's
    // GPIO registers: outputs are ignored and every pin reads 0. Built here, run
    // on a real board.
    printk("airoxr_gpio_board: skipped, QEMU has no ESP32-S3 GPIO model\n");
    ztest_test_skip();
#endif
    ZephyrGpio out(kOut);
    zassert_true(out.ready());
    zassert_true(out.configure(GpioMode::kOutput).has_value());
    auto v = out.get();
    zassert_true(v.has_value() && !v.value(), "an output must start inactive");
    for (int i = 0; i < 3; ++i) {
        zassert_true(out.set(true).has_value());
        v = out.get();
        zassert_true(v.has_value() && v.value(), "set on, read back off");
        zassert_true(out.set(false).has_value());
        v = out.get();
        zassert_true(v.has_value() && !v.value(), "set off, read back on");
    }
}

ZTEST_SUITE(airoxr_gpio_board, NULL, NULL, NULL, NULL, NULL);
