# SPDX-License-Identifier: Apache-2.0
# Host unit tests for Core. They build with Core's flags (no exceptions, no RTTI).

foreach(name IN ITEMS test_result test_action test_variant)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE airoxr::core)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
    endif()
    add_test(NAME ${name} COMMAND ${name})
endforeach()

# Expected name comes from the defconfig's file name (edge_defconfig -> "edge"),
# independently of what Kconfig produced, so the test catches a mismatch.
get_filename_component(_defconfig_name "${AIROXR_DEFCONFIG}" NAME)
string(REGEX REPLACE "_defconfig$" "" _expected_variant "${_defconfig_name}")
target_compile_definitions(test_variant PRIVATE AIROXR_EXPECTED_VARIANT="${_expected_variant}")
