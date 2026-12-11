# SPDX-License-Identifier: Apache-2.0
# Runs Core's host unit tests on Zephyr (native_sim, qemu_cortex_m3) under ztest.
cmake_minimum_required(VERSION 3.20.0)

get_filename_component(AIROXR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
list(APPEND EXTRA_ZEPHYR_MODULES "${AIROXR_ROOT}")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(airoxr_core_ztest LANGUAGES C CXX)

include("${AIROXR_ROOT}/cmake/AiroxrMessages.cmake")
file(GLOB test_msgs CONFIGURE_DEPENDS
    "${AIROXR_ROOT}/msgs/*/msg/*.msg"
    "${AIROXR_ROOT}/tests/msgs/*/msg/*.msg")
airoxr_generate_messages(
    TARGET airoxr_test_msgs
    OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/test_msgs"
    PYTHON "${PYTHON_EXECUTABLE}"
    MSG_FILES ${test_msgs})

target_sources(app PRIVATE
    src/main.cpp
    "${AIROXR_ROOT}/tests/test_result.cpp"
    "${AIROXR_ROOT}/tests/test_action.cpp"
    "${AIROXR_ROOT}/tests/test_variant.cpp"
    "${AIROXR_ROOT}/tests/test_cdr.cpp"
    "${AIROXR_ROOT}/tests/test_msgs.cpp"
    "${AIROXR_ROOT}/tests/test_crypto.cpp"
    "${AIROXR_ROOT}/tests/test_token.cpp"
    "${AIROXR_ROOT}/tests/test_action_log.cpp"
    "${AIROXR_ROOT}/tests/test_broker.cpp"
    "${AIROXR_ROOT}/tests/test_pal.cpp"
    "${AIROXR_ROOT}/tests/test_watchdog.cpp"
    "${AIROXR_ROOT}/tests/test_ros2_keys.cpp"
    "${AIROXR_ROOT}/tests/test_node.cpp"
    "${AIROXR_ROOT}/tests/test_hal.cpp"
    "${AIROXR_ROOT}/tests/test_hal_sim.cpp")
target_include_directories(app PRIVATE
    "${AIROXR_ROOT}/tests"
    "${CMAKE_CURRENT_BINARY_DIR}/test_msgs")
target_compile_definitions(app PRIVATE
    AIROXR_TEST_NO_MAIN
    AIROXR_EXPECTED_VARIANT="nano")
add_dependencies(app airoxr_test_msgs)
