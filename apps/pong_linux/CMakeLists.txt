# SPDX-License-Identifier: Apache-2.0
# pong_linux: answers each airoxr_msgs/Ping on airoxr/ping with a Pong on
# airoxr/pong. The Linux half of the two-tier check (tests/integration).
add_executable(pong_linux main.cpp)
target_link_libraries(pong_linux PRIVATE airoxr::core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(pong_linux PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
