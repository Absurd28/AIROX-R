# SPDX-License-Identifier: Apache-2.0
# Host unit tests for Core. They build with Core's flags (no exceptions, no RTTI).
# The same test sources run on Zephyr through tests/zephyr/core.

file(GLOB AIROXR_TEST_MSGS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/msgs/*/msg/*.msg")
airoxr_generate_messages(
    TARGET airoxr_test_msgs
    OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated"
    PYTHON "${Python3_EXECUTABLE}"
    MSG_FILES ${AIROXR_CORE_MSGS} ${AIROXR_TEST_MSGS})

function(airoxr_test_target name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE airoxr::core)
    # Test messages come first so they shadow nothing; core messages are identical.
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    add_dependencies(${name} airoxr_test_msgs)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
    endif()
endfunction()

foreach(name IN ITEMS test_result test_action test_variant test_cdr test_msgs
                     test_crypto test_token test_action_log test_broker
                     test_pal test_watchdog)
    airoxr_test_target(${name})
    add_test(NAME ${name} COMMAND ${name})
endforeach()

# Expected name comes from the defconfig's file name (edge_defconfig -> "edge"),
# independently of what Kconfig produced, so the test catches a mismatch.
get_filename_component(_defconfig_name "${AIROXR_DEFCONFIG}" NAME)
string(REGEX REPLACE "_defconfig$" "" _expected_variant "${_defconfig_name}")
target_compile_definitions(test_variant PRIVATE AIROXR_EXPECTED_VARIANT="${_expected_variant}")

# Cross-check CDR bytes against rosbags (an independent Python implementation).
airoxr_test_target(msg_golden)
add_test(NAME cdr_matches_rosbags
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_cdr_against_rosbags.py"
            --golden "$<TARGET_FILE:msg_golden>")

# Crypto against hashlib and PyNaCl; tokens made by scripts/airoxr-token.py.
airoxr_test_target(crypto_tool)
add_test(NAME crypto_matches_python
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_crypto.py"
            --tool "$<TARGET_FILE:crypto_tool>"
            --token-script "${PROJECT_SOURCE_DIR}/scripts/airoxr-token.py")

# Generator unit tests.
add_test(NAME msggen_unit
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}/msggen" -v)
