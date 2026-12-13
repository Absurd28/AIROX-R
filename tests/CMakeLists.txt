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
                     test_pal test_watchdog test_ros2_keys test_node
                     test_hal test_hal_linux test_hal_sim test_action_log_file)
    airoxr_test_target(${name})
    add_test(NAME ${name} COMMAND ${name})
endforeach()

# apps/base_controller's control logic, with fake devices.
airoxr_test_target(test_base_controller)
target_sources(test_base_controller PRIVATE "${PROJECT_SOURCE_DIR}/apps/base_controller/src/controller.cpp"
                                            "${PROJECT_SOURCE_DIR}/apps/common/arming.cpp")
target_include_directories(test_base_controller PRIVATE "${PROJECT_SOURCE_DIR}/apps/common")
add_test(NAME test_base_controller COMMAND test_base_controller)

# apps/navigator's control logic, with a fake base and a fake clock.
airoxr_test_target(test_navigator)
target_sources(test_navigator PRIVATE "${PROJECT_SOURCE_DIR}/apps/navigator/src/navigator.cpp")
add_test(NAME test_navigator COMMAND test_navigator)

# apps/nano_node (Nano Lite's node) with a fake LED.
airoxr_test_target(test_nano_node)
target_sources(test_nano_node PRIVATE "${PROJECT_SOURCE_DIR}/apps/nano_node/src/nano_node.cpp"
                                      "${PROJECT_SOURCE_DIR}/apps/common/arming.cpp")
target_include_directories(test_nano_node PRIVATE "${PROJECT_SOURCE_DIR}/apps/common")
add_test(NAME test_nano_node COMMAND test_nano_node)

# apps/update_node's Updater (installing over the bus) with a fake slot.
airoxr_test_target(test_update_node)
target_sources(test_update_node PRIVATE "${PROJECT_SOURCE_DIR}/apps/common/updater.cpp")
target_include_directories(test_update_node PRIVATE "${PROJECT_SOURCE_DIR}/apps/common")
add_test(NAME test_update_node COMMAND test_update_node)

# apps/update_agent's parts (file slot, boot state, test start) with shell-script images.
airoxr_test_target(test_update_agent)
target_sources(test_update_agent PRIVATE "${PROJECT_SOURCE_DIR}/apps/update_agent/src/agent.cpp"
                                         "${PROJECT_SOURCE_DIR}/apps/common/updater.cpp")
target_include_directories(test_update_agent PRIVATE "${PROJECT_SOURCE_DIR}/apps/update_agent/src"
                                                     "${PROJECT_SOURCE_DIR}/apps/common")
add_test(NAME test_update_agent COMMAND test_update_agent)

# ZenohTransport against a real router. zenohd 1.10.2 (the standalone release
# zip) is looked for in ~/.cache/airoxr-zenohd; without it the test is skipped.
if(CONFIG_AIROXR_TRANSPORT_ZENOH)
    find_program(AIROXR_ZENOHD zenohd PATHS "$ENV{HOME}/.cache/airoxr-zenohd" NO_DEFAULT_PATH)
    find_program(AIROXR_ZENOHD zenohd)
    airoxr_test_target(test_zenoh)
    add_test(NAME test_zenoh
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/with_zenohd.sh" "${AIROXR_ZENOHD}" $<TARGET_FILE:test_zenoh>)
    set_tests_properties(test_zenoh PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)

    # The sim device backend against the MuJoCo simulator, through the router.
    # Skipped when Python lacks requirements-sim.txt.
    airoxr_test_target(sim_link)
    add_test(NAME sim_link
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/with_zenohd.sh" "${AIROXR_ZENOHD}"
                bash "${CMAKE_CURRENT_SOURCE_DIR}/with_sim.sh" "${Python3_EXECUTABLE}" rover
                $<TARGET_FILE:sim_link> rover)
    set_tests_properties(sim_link PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)
endif()

# The simulator's own tests (physics and CDR; no network).
add_test(NAME sim_unit
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/run_sim_unit.sh" "${Python3_EXECUTABLE}")
set_tests_properties(sim_unit PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)

# Expected name comes from the defconfig's file name (edge_defconfig -> "edge",
# nano_coop_defconfig -> "nano"), independently of what Kconfig produced, so
# the test catches a mismatch.
get_filename_component(_defconfig_name "${AIROXR_DEFCONFIG}" NAME)
string(REGEX REPLACE "_.*$" "" _expected_variant "${_defconfig_name}")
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

# ROS 2 type hashes (RIHS01) against rosbags and ROS 2's published value.
add_test(NAME type_hashes_match_ros2
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_type_hashes.py"
            --gen-dir "${CMAKE_CURRENT_BINARY_DIR}/generated")

# Generator unit tests.
add_test(NAME msggen_unit
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}/msggen" -v)
