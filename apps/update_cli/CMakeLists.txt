# SPDX-License-Identifier: Apache-2.0
# update_cli: installs a firmware image on apps/update_node over the bus (Linux).
add_executable(update_cli main.cpp)
target_link_libraries(update_cli PRIVATE airoxr::core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(update_cli PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
