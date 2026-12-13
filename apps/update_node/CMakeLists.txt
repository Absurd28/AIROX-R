# SPDX-License-Identifier: Apache-2.0
# update_node for Zephyr under MCUboot (west build --sysbuild). Emulated on the
# ESP32-S3 in Espressif's QEMU by tests/integration/ota_rollback.sh. The update
# logic (apps/common/updater.cpp) is unit-tested on the host: tests/test_update_node.cpp.
cmake_minimum_required(VERSION 3.20.0)

get_filename_component(AIROXR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
list(APPEND EXTRA_ZEPHYR_MODULES "${AIROXR_ROOT}")
set(AIROXR_ZENOH_PICO_MODULE "$ENV{ZEPHYR_BASE}/../modules/lib/zenoh-pico")
if(NOT EXISTS "${AIROXR_ZENOH_PICO_MODULE}/zephyr/module.yml")
    message(FATAL_ERROR "zenoh-pico module missing at ${AIROXR_ZENOH_PICO_MODULE}; run scripts/zephyr-setup.sh")
endif()
list(APPEND EXTRA_ZEPHYR_MODULES "${AIROXR_ZENOH_PICO_MODULE}")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(update_node LANGUAGES C CXX)

target_sources(app PRIVATE src/main.cpp ../common/updater.cpp ../common/time_sync.cpp)
target_include_directories(app PRIVATE ../common)
