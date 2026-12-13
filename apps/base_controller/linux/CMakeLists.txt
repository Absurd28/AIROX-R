# SPDX-License-Identifier: Apache-2.0
# base_controller for Linux. The same sources build for Zephyr from
# apps/base_controller (west build).
add_executable(base_controller ../src/main.cpp ../src/controller.cpp ../../common/arming.cpp
                               ../../common/image_confirm.cpp)
target_include_directories(base_controller PRIVATE ../../common)
target_link_libraries(base_controller PRIVATE airoxr::core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(base_controller PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
