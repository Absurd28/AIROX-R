# SPDX-License-Identifier: Apache-2.0
# The Zephyr device backends against Zephyr's own emulators (native_sim):
# gpio_emul, fake-pwm, uart_emul and the BMI160 emulator on the I2C emulator.
cmake_minimum_required(VERSION 3.20.0)

get_filename_component(AIROXR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
list(APPEND EXTRA_ZEPHYR_MODULES "${AIROXR_ROOT}")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(airoxr_hal_ztest LANGUAGES C CXX)

target_sources(app PRIVATE src/main.cpp)
