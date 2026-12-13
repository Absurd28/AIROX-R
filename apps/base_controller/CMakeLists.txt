# SPDX-License-Identifier: Apache-2.0
# base_controller for Zephyr (west build). Simulated on mps2/an385 in QEMU
# with user networking, driving the MuJoCo rover's devices over Zenoh; see
# tests/integration/sim_drive.sh --zephyr. The Linux build is linux/.
cmake_minimum_required(VERSION 3.20.0)

get_filename_component(AIROXR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
list(APPEND EXTRA_ZEPHYR_MODULES "${AIROXR_ROOT}")
set(AIROXR_ZENOH_PICO_MODULE "$ENV{ZEPHYR_BASE}/../modules/lib/zenoh-pico")
if(NOT EXISTS "${AIROXR_ZENOH_PICO_MODULE}/zephyr/module.yml")
    message(FATAL_ERROR "zenoh-pico module missing at ${AIROXR_ZENOH_PICO_MODULE}; run scripts/zephyr-setup.sh")
endif()
list(APPEND EXTRA_ZEPHYR_MODULES "${AIROXR_ZENOH_PICO_MODULE}")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(base_controller LANGUAGES C CXX)

target_sources(app PRIVATE src/main.cpp src/controller.cpp ../common/time_sync.cpp ../common/arming.cpp
                           ../common/image_confirm.cpp)
target_include_directories(app PRIVATE ../common)
if(CONFIG_AIROXR_BASE_UPDATES)
    target_sources(app PRIVATE ../common/updater.cpp)
endif()
if(CONFIG_WIFI)
    target_sources(app PRIVATE ../common/wifi_up.cpp)
endif()
