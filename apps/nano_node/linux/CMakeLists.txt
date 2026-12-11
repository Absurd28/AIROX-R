# SPDX-License-Identifier: Apache-2.0
# nano_node for Linux: Nano Lite's node with an in-memory LED. The ESP8266
# firmware (ports/esp8266) builds the same apps/nano_node/src.
add_executable(nano_node main.cpp ../src/nano_node.cpp ../../common/arming.cpp)
target_include_directories(nano_node PRIVATE ../src ../../common)
target_link_libraries(nano_node PRIVATE airoxr::core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nano_node PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
