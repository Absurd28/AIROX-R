# SPDX-License-Identifier: Apache-2.0
# Host tests for the ESP8266 port's portable code (ports/esp8266/lib).
# Standalone on purpose: cmake -S ports/esp8266/tests -B build/esp8266-tests
cmake_minimum_required(VERSION 3.20)
project(airoxr_esp8266_tests LANGUAGES CXX)

get_filename_component(PORT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
get_filename_component(REPO_ROOT "${PORT_ROOT}/../.." ABSOLUTE)

add_executable(test_web
    test_web.cpp
    "${PORT_ROOT}/lib/http_path.cpp"
    "${PORT_ROOT}/lib/ws_frame.cpp"
    "${PORT_ROOT}/lib/relay_proto.cpp"
    "${PORT_ROOT}/lib/sched.cpp"
    "${PORT_ROOT}/lib/health_policy.cpp")
target_include_directories(test_web PRIVATE "${PORT_ROOT}/lib" "${REPO_ROOT}/tests")
target_compile_features(test_web PRIVATE cxx_std_17)
set_target_properties(test_web PROPERTIES CXX_EXTENSIONS OFF)
# Same rules as on the board: no exceptions, no RTTI, warnings are errors.
target_compile_options(test_web PRIVATE -fno-exceptions -fno-rtti
    -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror
    -fsanitize=address,undefined -fno-sanitize-recover=all)
target_link_options(test_web PRIVATE -fsanitize=address,undefined)

enable_testing()
add_test(NAME test_web COMMAND test_web)
