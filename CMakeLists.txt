cmake_minimum_required(VERSION 3.25)
project(airoxr VERSION 0.0.1 DESCRIPTION "AIROX-R robotics OS family" LANGUAGES CXX)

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

add_library(airoxr_core
    core/src/action.cpp
    core/src/cdr.cpp
    core/src/variant.cpp)
add_library(airoxr::core ALIAS airoxr_core)
add_dependencies(airoxr_core airoxr_core_msgs)
target_include_directories(airoxr_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/core/include"
    "${AIROXR_GEN_DIR}/include"
    "${AIROXR_GEN_DIR}/msgs")
target_compile_features(airoxr_core PUBLIC cxx_std_17)
set_target_properties(airoxr_core PROPERTIES CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(airoxr_core PUBLIC -fno-exceptions -fno-rtti)
    target_compile_options(airoxr_core PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()

if(AIROXR_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
