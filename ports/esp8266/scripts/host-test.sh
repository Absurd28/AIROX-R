#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build and run the host tests for ports/esp8266/lib (with ASan and UBSan).
# CMake and the tools dislike some characters in paths (an apostrophe, for
# one), so this tests a copy in ~/.cache/airoxr-esp8266/port-src.
#   ports/esp8266/scripts/host-test.sh
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
WORK="${AIROXR_ESP8266_WORK:-$HOME/.cache/airoxr-esp8266}"
COPY="$WORK/port-src"

rm -rf "$COPY"
mkdir -p "$COPY"
tar -C "$REPO" -cf - ports/esp8266/lib ports/esp8266/tests tests/check.hpp | tar -C "$COPY" -xf -

cmake -S "$COPY/ports/esp8266/tests" -B "$WORK/host-build" -G Ninja -DCMAKE_BUILD_TYPE=Debug >/dev/null
cmake --build "$WORK/host-build"
ctest --test-dir "$WORK/host-build" --output-on-failure
