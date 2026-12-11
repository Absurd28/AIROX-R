# SPDX-License-Identifier: Apache-2.0
# airoxr_generate_messages(): generate C++ message headers from .msg files.
#
#   airoxr_generate_messages(
#       TARGET    <name>            custom target that generates the headers
#       OUT_DIR   <dir>             headers go to <dir>/<package>/msg/<name>.hpp
#       PYTHON    <python>          interpreter to run the generator
#       MSG_FILES <file.msg>...)    every message needed, dependencies included
#
# Add OUT_DIR to the include path of anything that uses the messages, and make
# it depend on TARGET. Used by the host build and by the Zephyr module.

set(AIROXR_MSGGEN "${CMAKE_CURRENT_LIST_DIR}/../scripts/msggen/msggen.py")
get_filename_component(AIROXR_MSGGEN "${AIROXR_MSGGEN}" ABSOLUTE)
# Storage for unbounded fields with fixed containers (Nano, Space).
set(AIROXR_MSG_CAPACITIES "${CMAKE_CURRENT_LIST_DIR}/../msgs/capacities.txt")
get_filename_component(AIROXR_MSG_CAPACITIES "${AIROXR_MSG_CAPACITIES}" ABSOLUTE)

function(airoxr_generate_messages)
    cmake_parse_arguments(ARG "" "TARGET;OUT_DIR;PYTHON" "MSG_FILES" ${ARGN})
    if(NOT ARG_TARGET OR NOT ARG_OUT_DIR OR NOT ARG_PYTHON OR NOT ARG_MSG_FILES)
        message(FATAL_ERROR "airoxr_generate_messages: TARGET, OUT_DIR, PYTHON and MSG_FILES are required")
    endif()

    # The generator knows the output names (snake_case headers); ask it.
    execute_process(
        COMMAND "${ARG_PYTHON}" "${AIROXR_MSGGEN}" --out-dir "${ARG_OUT_DIR}" --list-outputs ${ARG_MSG_FILES}
        OUTPUT_VARIABLE outputs
        ERROR_VARIABLE errors
        RESULT_VARIABLE result
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "msggen failed:\n${errors}")
    endif()
    string(REPLACE "\n" ";" outputs "${outputs}")

    add_custom_command(
        OUTPUT ${outputs}
        COMMAND "${ARG_PYTHON}" "${AIROXR_MSGGEN}" --out-dir "${ARG_OUT_DIR}"
                --capacities "${AIROXR_MSG_CAPACITIES}" ${ARG_MSG_FILES}
        DEPENDS ${ARG_MSG_FILES} "${AIROXR_MSGGEN}" "${AIROXR_MSG_CAPACITIES}"
        COMMENT "Generating message headers (${ARG_TARGET})"
        VERBATIM)
    add_custom_target(${ARG_TARGET} DEPENDS ${outputs})
endfunction()
