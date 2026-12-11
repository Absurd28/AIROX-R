# SPDX-License-Identifier: Apache-2.0
# teleop_cli: arms apps/base_controller and sends it /cmd_vel (Linux).
add_executable(teleop_cli main.cpp)
target_link_libraries(teleop_cli PRIVATE airoxr::core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(teleop_cli PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
