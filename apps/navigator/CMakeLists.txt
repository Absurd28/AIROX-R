# SPDX-License-Identifier: Apache-2.0
# navigator: drives the base to goals from wheel odometry (Linux).
add_executable(navigator src/main.cpp src/navigator.cpp)
target_link_libraries(navigator PRIVATE airoxr::core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(navigator PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
