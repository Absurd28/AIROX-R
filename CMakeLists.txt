cmake_minimum_required(VERSION 3.25)
project(airoxr VERSION 0.0.1 DESCRIPTION "AIROX-R robotics OS family" LANGUAGES C CXX)

# ---------------------------------------------------------------------------
# Variant selection: a defconfig goes through Kconfig into config.h and
# config.cmake. Pick one with -DAIROXR_DEFCONFIG=... or a CMake preset.
# ---------------------------------------------------------------------------
set(AIROXR_DEFCONFIG "${CMAKE_CURRENT_SOURCE_DIR}/configs/edge_defconfig"
    CACHE FILEPATH "Variant defconfig to build")
option(AIROXR_BUILD_TESTS "Build the unit tests" ON)

find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)

set(AIROXR_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(GLOB AIROXR_KCONFIG_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Kconfig*")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${AIROXR_KCONFIG_FILES} "${AIROXR_DEFCONFIG}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/kconfig.py")

execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/kconfig.py"
            --kconfig "${CMAKE_CURRENT_SOURCE_DIR}/Kconfig"
            --defconfig "${AIROXR_DEFCONFIG}"
            --out-dir "${AIROXR_GEN_DIR}"
    RESULT_VARIABLE kconfig_result)
if(NOT kconfig_result EQUAL 0)
    message(FATAL_ERROR "Kconfig failed for ${AIROXR_DEFCONFIG}")
endif()
include("${AIROXR_GEN_DIR}/config.cmake")
message(STATUS "AIROX-R variant: ${CONFIG_AIROXR_VARIANT_NAME} (${AIROXR_DEFCONFIG})")

# menuconfig: edit the generated .config interactively (needs a terminal).
add_custom_target(menuconfig
    COMMAND ${CMAKE_COMMAND} -E env "KCONFIG_CONFIG=${AIROXR_GEN_DIR}/.config"
            "${Python3_EXECUTABLE}" -m menuconfig "${CMAKE_CURRENT_SOURCE_DIR}/Kconfig"
    USES_TERMINAL)

# ---------------------------------------------------------------------------
# Core. It always builds the way it must on a microcontroller: C++17, no
# exceptions, no RTTI. Code that compiles here therefore fits Nano too.
# ---------------------------------------------------------------------------
include(cmake/AiroxrMessages.cmake)
file(GLOB AIROXR_CORE_MSGS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/msgs/*/msg/*.msg")
airoxr_generate_messages(
    TARGET airoxr_core_msgs
    OUT_DIR "${AIROXR_GEN_DIR}/msgs"
    PYTHON "${Python3_EXECUTABLE}"
    MSG_FILES ${AIROXR_CORE_MSGS})

# Monocypher (third_party/monocypher, BSD-2-Clause): Ed25519 for signed tokens.
# Vendored unchanged, so it builds without Core's warning flags.
add_library(airoxr_monocypher STATIC
    third_party/monocypher/monocypher.c
    third_party/monocypher/monocypher-ed25519.c)
target_include_directories(airoxr_monocypher PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/monocypher")
set_target_properties(airoxr_monocypher PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)

add_library(airoxr_core
    core/src/action.cpp
    core/src/action_log.cpp
    core/src/broker.cpp
    core/src/cdr.cpp
    core/src/crypto.cpp
    core/src/hal.cpp
    core/src/hal_sim.cpp
    core/src/token.cpp
    core/src/variant.cpp
    core/src/node.cpp
    core/src/ros2_keys.cpp
    core/src/transport.cpp
    core/src/watchdog.cpp
    core/src/zenoh_transport.cpp
    core/src/linux/action_log_file.cpp
    core/src/linux/hal.cpp)
add_library(airoxr::core ALIAS airoxr_core)
if(CONFIG_AIROXR_PAL_COOPERATIVE)
    # No threads: the ESP8266's configuration, tested here with the host's port.
    target_sources(airoxr_core PRIVATE core/src/coop/pal.cpp core/src/coop/port_posix.cpp)
else()
    target_sources(airoxr_core PRIVATE core/src/linux/pal.cpp)
endif()
add_dependencies(airoxr_core airoxr_core_msgs)
target_include_directories(airoxr_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/core/include"
    "${AIROXR_GEN_DIR}/include"
    "${AIROXR_GEN_DIR}/msgs")
find_package(Threads REQUIRED)
target_link_libraries(airoxr_core PUBLIC airoxr_monocypher Threads::Threads)
target_compile_features(airoxr_core PUBLIC cxx_std_17)
set_target_properties(airoxr_core PROPERTIES CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(airoxr_core PUBLIC -fno-exceptions -fno-rtti)
    target_compile_options(airoxr_core PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
    # Bounds-check standard containers in host builds (as Ubuntu's compiler
    # does by default), so an out-of-range index fails a test here too.
    target_compile_definitions(airoxr_core PUBLIC _GLIBCXX_ASSERTIONS)
endif()

# zenoh-pico (Apache-2.0 OR EPL-2.0) for the Zenoh transport, fetched at
# configure time and checked against a pinned SHA-256. Point
# AIROXR_ZENOH_PICO_URL at a mirror or a local file:// copy to build offline.
if(CONFIG_AIROXR_TRANSPORT_ZENOH)
    include(FetchContent)
    set(AIROXR_ZENOH_PICO_URL
        "https://github.com/eclipse-zenoh/zenoh-pico/archive/refs/tags/1.10.2.tar.gz"
        CACHE STRING "zenoh-pico 1.10.2 source tarball")
    FetchContent_Declare(zenohpico
        URL "${AIROXR_ZENOH_PICO_URL}"
        URL_HASH SHA256=e862b5faecdc97c1c35de2c38fe4125887dccd582bd975352bf67e1a900fcb19
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SYSTEM)
    if(CONFIG_AIROXR_PAL_COOPERATIVE)
        # The board's zenoh-pico options (ports/esp8266): one thread, TCP
        # client only, small buffers. Reads wait at most 1 ms, so polling
        # never stalls the cooperative loop (the handshake retries until its
        # own deadline).
        set(Z_FEATURE_MULTI_THREAD 0 CACHE STRING "" FORCE)
        set(Z_FEATURE_QUERY 0 CACHE STRING "" FORCE)
        set(Z_FEATURE_QUERYABLE 0 CACHE STRING "" FORCE)
        set(Z_FEATURE_SCOUTING 0 CACHE STRING "" FORCE)
        set(Z_FEATURE_LINK_UDP_MULTICAST 0 CACHE STRING "" FORCE)
        set(Z_FEATURE_LINK_UDP_UNICAST 0 CACHE STRING "" FORCE)
        set(Z_FEATURE_MULTICAST_TRANSPORT 0 CACHE STRING "" FORCE)
        set(Z_FEATURE_UNICAST_PEER 0 CACHE STRING "" FORCE)
        # Interest and matching off: Core uses neither, and with interest on
        # the board keeps a copy of every matching remote declaration (the
        # ESP8266 has about 20 KB of heap for the whole bus).
        set(Z_FEATURE_INTEREST 0 CACHE STRING "" FORCE)
        set(Z_FEATURE_MATCHING 0 CACHE STRING "" FORCE)
        # 512-byte batches: the rx and tx batch buffers are allocated when the
        # session opens, late in the board's start-up when the heap is already
        # fragmented. A message bigger than a batch is sent in fragments.
        set(BATCH_UNICAST_SIZE 512 CACHE STRING "" FORCE)
        set(FRAG_MAX_SIZE 1024 CACHE STRING "" FORCE)
        set(Z_CONFIG_SOCKET_TIMEOUT 1 CACHE STRING "" FORCE)
        # A handshake that gets no answer gives up after 3 s, not 10: on the
        # board every second of it is a second the LAN site does not answer.
        set(Z_TRANSPORT_CONNECT_TIMEOUT 3000 CACHE STRING "" FORCE)
    endif()
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_EXAMPLES OFF)
    set(BUILD_TOOLS OFF)
    set(BUILD_TESTING OFF)
    FetchContent_MakeAvailable(zenohpico)
    if(CONFIG_AIROXR_PAL_COOPERATIVE)
        # zenoh-pico 1.10.2 builds itself with -Werror, and with features
        # turned off some of its own helpers go unused. Its warnings stay
        # visible but do not fail the build; Core keeps -Werror.
        target_compile_options(zenohpico_static PRIVATE -Wno-error)
    endif()
    target_link_libraries(airoxr_core PUBLIC zenohpico::lib)
endif()

# Apps: pong_linux (the Linux half of the two-tier check), base_controller and
# teleop_cli (the simulated drive, tests/integration/sim_drive.sh), nano_node
# (Nano Lite's node, tests/integration/nano_bus.sh), update_cli and
# update_agent (installing firmware; the Linux rover's update path).
if(CONFIG_AIROXR_TRANSPORT_ZENOH)
    add_subdirectory(apps/pong_linux)
    add_subdirectory(apps/base_controller/linux)
    add_subdirectory(apps/navigator)
    add_subdirectory(apps/teleop_cli)
    add_subdirectory(apps/update_cli)
    add_subdirectory(apps/update_agent)
    add_subdirectory(apps/airoxr_log)
    add_subdirectory(apps/nano_node/linux)
endif()

# The airoxr-edge package (edge/), for the edge-arm64 preset.
option(AIROXR_EDGE_PACKAGE "Build the airoxr-edge Debian package (arm64)" OFF)
if(AIROXR_EDGE_PACKAGE)
    if(NOT CONFIG_AIROXR_TRANSPORT_ZENOH)
        message(FATAL_ERROR "AIROXR_EDGE_PACKAGE needs the Zenoh transport (configs/edge_defconfig)")
    endif()
    add_subdirectory(edge)
endif()

if(AIROXR_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
