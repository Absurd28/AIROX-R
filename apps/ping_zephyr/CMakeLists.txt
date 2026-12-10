# SPDX-License-Identifier: Apache-2.0
# ping_zephyr: the Zephyr half of the two-tier check. Simulated on mps2/an385
# in QEMU with user networking (no TAP device or root needed); see
# boards/mps2_an385.conf. Needs the zenoh-pico module that
# scripts/zephyr-setup.sh puts in the workspace.
cmake_minimum_required(VERSION 3.20.0)

get_filename_component(AIROXR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
list(APPEND EXTRA_ZEPHYR_MODULES "${AIROXR_ROOT}")
set(AIROXR_ZENOH_PICO_MODULE "$ENV{ZEPHYR_BASE}/../modules/lib/zenoh-pico")
if(NOT EXISTS "${AIROXR_ZENOH_PICO_MODULE}/zephyr/module.yml")
    message(FATAL_ERROR "zenoh-pico module missing at ${AIROXR_ZENOH_PICO_MODULE}; run scripts/zephyr-setup.sh")
endif()
list(APPEND EXTRA_ZEPHYR_MODULES "${AIROXR_ZENOH_PICO_MODULE}")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(ping_zephyr LANGUAGES C CXX)

target_sources(app PRIVATE src/main.cpp)
