# SPDX-License-Identifier: Apache-2.0
# update_agent: the Linux rover's update path (A/B slots, test start, revert).
# Its parts (src/agent.cpp) are unit-tested on the host: tests/test_update_agent.cpp.
add_executable(update_agent src/main.cpp src/agent.cpp ../common/updater.cpp)
target_include_directories(update_agent PRIVATE src ../common)
target_link_libraries(update_agent PRIVATE airoxr::core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(update_agent PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
