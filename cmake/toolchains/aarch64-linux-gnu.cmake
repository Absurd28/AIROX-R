# SPDX-License-Identifier: Apache-2.0
# Cross-compiling for arm64 Linux (AIROX-R Edge). The compiler comes from PATH
# or from scripts/get-aarch64-toolchain.sh's unpacked copy, whose root is
# AIROXR_AARCH64_ROOT (environment or cache variable).
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if(NOT DEFINED AIROXR_AARCH64_ROOT AND DEFINED ENV{AIROXR_AARCH64_ROOT})
    set(AIROXR_AARCH64_ROOT "$ENV{AIROXR_AARCH64_ROOT}")
endif()
set(AIROXR_AARCH64_ROOT "${AIROXR_AARCH64_ROOT}" CACHE PATH
    "Unpacked cross-compiler root (scripts/get-aarch64-toolchain.sh); empty to use PATH")

if(AIROXR_AARCH64_ROOT)
    set(_bin "${AIROXR_AARCH64_ROOT}/usr/bin/")
    # Debian's cross-compiler finds its arm64 headers and libraries under
    # <root>/usr/aarch64-linux-gnu relative to where it is unpacked; the
    # sysroot makes the linker's built-in paths, and the default include
    # paths, resolve under the unpacked root instead of the host's /usr.
    set(CMAKE_SYSROOT "${AIROXR_AARCH64_ROOT}")
else()
    set(_bin "")
endif()
set(CMAKE_C_COMPILER "${_bin}aarch64-linux-gnu-gcc")
set(CMAKE_CXX_COMPILER "${_bin}aarch64-linux-gnu-g++")
set(CMAKE_AR "${_bin}aarch64-linux-gnu-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB "${_bin}aarch64-linux-gnu-ranlib" CACHE FILEPATH "")
set(CMAKE_STRIP "${_bin}aarch64-linux-gnu-strip" CACHE FILEPATH "")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
