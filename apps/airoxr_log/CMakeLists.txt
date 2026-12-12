# SPDX-License-Identifier: Apache-2.0
# airoxr-log: prints and verifies an action log file (Linux).
add_executable(airoxr_log main.cpp)
target_link_libraries(airoxr_log PRIVATE airoxr::core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(airoxr_log PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
