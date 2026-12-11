# SPDX-License-Identifier: Apache-2.0
# Core's Zephyr GPIO backend on a board's own GPIO controller (not an
# emulator): set an output and read the pin back, as the broker's read-back
# does. For the ESP32-S3 DevKitC; in Espressif's QEMU, which has no S3 GPIO
# model, it builds and reports itself skipped.
cmake_minimum_required(VERSION 3.20.0)

get_filename_component(AIROXR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
list(APPEND EXTRA_ZEPHYR_MODULES "${AIROXR_ROOT}")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(airoxr_gpio_board_ztest LANGUAGES C CXX)

target_sources(app PRIVATE src/main.cpp)
