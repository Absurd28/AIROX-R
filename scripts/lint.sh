#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Check formatting (clang-format) and Core's code (clang-tidy).
#
#   scripts/lint.sh [build-dir [coop-build-dir]]
#
# build-dir defaults to build/edge-host. clang-tidy needs a configured and
# built tree (compile_commands.json and the generated headers), e.g.
#   cmake --preset edge-host && cmake --build --preset edge-host
# The cooperative PAL (core/src/coop) is only in the nano-coop-host build; it
# is checked when that build is given (or exists at build/nano-coop-host).
# Install the pinned tools with: pip install -r requirements-lint.txt
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."
BUILD="${1:-build/edge-host}"
COOP_BUILD="${2:-build/nano-coop-host}"

mapfile -t files < <(git ls-files -co --exclude-standard '*.cpp' '*.hpp' '*.h' ':!third_party/')
echo "lint: clang-format on ${#files[@]} files"
clang-format --dry-run --Werror "${files[@]}"

if [ ! -f "$BUILD/compile_commands.json" ]; then
    echo "lint: $BUILD/compile_commands.json not found; configure and build first" >&2
    exit 1
fi
echo "lint: clang-tidy on core/src (Linux PAL; the Zephyr PAL is checked by the Zephyr build)"
clang-tidy -p "$BUILD" --quiet core/src/*.cpp core/src/linux/*.cpp
if [ -f "$COOP_BUILD/compile_commands.json" ]; then
    echo "lint: clang-tidy on the cooperative PAL and single-threaded Zenoh ($COOP_BUILD)"
    clang-tidy -p "$COOP_BUILD" --quiet core/src/coop/*.cpp core/src/zenoh_transport.cpp
elif [ -n "${2:-}" ]; then
    echo "lint: $COOP_BUILD/compile_commands.json not found; configure and build first" >&2
    exit 1
fi
echo "lint: clean"
