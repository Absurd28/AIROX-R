#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Run Core's tests on Zephyr with twister. Run scripts/zephyr-setup.sh first.
#
#   scripts/zephyr-test.sh [twister args...]
#
# Default platforms: native_sim/native/64 and qemu_cortex_m3 (needs the SDK's
# arm-zephyr-eabi toolchain: zephyr-setup.sh --sdk). Output goes to
# ~/.cache/airoxr-twister-out, outside the repository and the workspace.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WS="${AIROXR_ZEPHYR_WS:-$HOME/.cache/airoxr-zephyr}"
export ZEPHYR_BASE="$WS/zephyr"

args=("$@")
[ ${#args[@]} -gt 0 ] || args=(-p native_sim/native/64 -p qemu_cortex_m3)

# Zephyr's generated build commands break on a quote or space in the source
# path, and twister resolves symlinks, so test a copy of the sources instead.
case "$REPO" in
    *\'* | *\"* | *" "*)
        rm -rf "$HOME/.cache/airoxr-src"
        mkdir -p "$HOME/.cache/airoxr-src"
        tar -C "$REPO" --exclude=./build --exclude=./.git -cf - . | tar -C "$HOME/.cache/airoxr-src" -xf -
        echo "zephyr-test: testing a copy of the sources in $HOME/.cache/airoxr-src (path has a quote or space)"
        REPO="$HOME/.cache/airoxr-src"
        ;;
esac

cd "$WS"
west twister -T "$REPO/tests/zephyr" "${args[@]}" \
    -O "$HOME/.cache/airoxr-twister-out" -v --inline-logs
