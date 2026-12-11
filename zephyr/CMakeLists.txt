# SPDX-License-Identifier: Apache-2.0
# AIROX-R Core as a Zephyr library. Zephyr's own C++ settings apply: with the
# defaults (no CONFIG_CPP_EXCEPTIONS, no CONFIG_CPP_RTTI) Core builds without
# exceptions or RTTI, as on the host.

if(CONFIG_AIROXR)
    get_filename_component(AIROXR_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

    include("${AIROXR_ROOT}/cmake/AiroxrMessages.cmake")
    file(GLOB AIROXR_CORE_MSGS CONFIGURE_DEPENDS "${AIROXR_ROOT}/msgs/*/msg/*.msg")
    airoxr_generate_messages(
        TARGET airoxr_core_msgs
        OUT_DIR "${CMAKE_BINARY_DIR}/airoxr/msgs"
        PYTHON "${PYTHON_EXECUTABLE}"
        MSG_FILES ${AIROXR_CORE_MSGS})

    zephyr_library_named(airoxr_core)
    zephyr_library_sources(
        "${AIROXR_ROOT}/core/src/action.cpp"
        "${AIROXR_ROOT}/core/src/action_log.cpp"
        "${AIROXR_ROOT}/core/src/broker.cpp"
        "${AIROXR_ROOT}/core/src/cdr.cpp"
        "${AIROXR_ROOT}/core/src/crypto.cpp"
        "${AIROXR_ROOT}/core/src/hal.cpp"
        "${AIROXR_ROOT}/core/src/hal_sim.cpp"
        "${AIROXR_ROOT}/core/src/token.cpp"
        "${AIROXR_ROOT}/core/src/variant.cpp"
        "${AIROXR_ROOT}/core/src/node.cpp"
        "${AIROXR_ROOT}/core/src/ros2_keys.cpp"
        "${AIROXR_ROOT}/core/src/transport.cpp"
        "${AIROXR_ROOT}/core/src/watchdog.cpp"
        "${AIROXR_ROOT}/core/src/zenoh_transport.cpp"
        "${AIROXR_ROOT}/core/src/zephyr/hal.cpp"
        "${AIROXR_ROOT}/core/src/zephyr/pal.cpp"
        # Monocypher (BSD-2-Clause), vendored unchanged: Ed25519 for signed tokens.
        "${AIROXR_ROOT}/third_party/monocypher/monocypher.c"
        "${AIROXR_ROOT}/third_party/monocypher/monocypher-ed25519.c")
    # include/ holds a config.h shim: Zephyr already defines the CONFIG_* macros.
    zephyr_include_directories(
        "${AIROXR_ROOT}/core/include"
        "${AIROXR_ROOT}/third_party/monocypher"
        "${CMAKE_CURRENT_LIST_DIR}/include"
        "${CMAKE_BINARY_DIR}/airoxr/msgs")
    add_dependencies(airoxr_core airoxr_core_msgs)
endif()
