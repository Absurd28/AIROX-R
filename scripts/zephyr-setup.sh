#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Create a pinned Zephyr workspace outside the repository, for building and
# testing Core as a Zephyr module. Used both locally and in CI.
#
#   scripts/zephyr-setup.sh [--sdk]
#
# Environment:
#   AIROXR_ZEPHYR_WS   workspace directory (default: ~/.cache/airoxr-zephyr)
#   AIROXR_ZEPHYR_REV  Zephyr tag (default: v4.5.0)
#
# Only the zephyr repository and the modules the test boards need are fetched
# (native_sim needs none; Cortex-M boards need CMSIS), plus zenoh-pico. --sdk also installs the
# Zephyr SDK's arm-zephyr-eabi toolchain and host tools, for qemu_cortex_m3.
# West, ninja and Python packages go into whatever Python environment is active.
# The SDK goes to ~/zephyr-sdk-<version>, where Zephyr finds it.
set -euo pipefail

WS="${AIROXR_ZEPHYR_WS:-$HOME/.cache/airoxr-zephyr}"
REV="${AIROXR_ZEPHYR_REV:-v4.5.0}"
MODULES=(cmsis cmsis_6)
WITH_SDK=0
[ "${1:-}" = "--sdk" ] && WITH_SDK=1

python -m pip install -q "west==1.5.0" "ninja==1.13.2"

if [ ! -d "$WS/.west" ]; then
    mkdir -p "$WS"
    west init -m https://github.com/zephyrproject-rtos/zephyr --mr "$REV" -o=--depth=1 "$WS"
fi
cd "$WS"
have_rev="$(git -C zephyr describe --tags --exact-match 2>/dev/null || true)"
if [ "$have_rev" != "$REV" ]; then
    echo "zephyr-setup: workspace has '${have_rev:-unknown}', expected $REV; remove $WS and rerun" >&2
    exit 1
fi
west update -o=--depth=1 -n "${MODULES[@]}"
python -m pip install -q -r zephyr/scripts/requirements-base.txt -r zephyr/scripts/requirements-build-test.txt -r zephyr/scripts/requirements-run-test.txt

# zenoh-pico 1.10.2, a Zephyr module of its own (not in Zephyr's manifest), for
# the Zenoh transport. The same release tarball and SHA-256 as host builds.
ZP_VERSION=1.10.2
ZP_SHA256=e862b5faecdc97c1c35de2c38fe4125887dccd582bd975352bf67e1a900fcb19
ZP_DIR="$WS/modules/lib/zenoh-pico"
if [ ! -f "$ZP_DIR/.airoxr-$ZP_VERSION" ]; then
    rm -rf "$ZP_DIR" && mkdir -p "$ZP_DIR"
    curl -sSLf -o "$WS/zenoh-pico.tar.gz"         "https://github.com/eclipse-zenoh/zenoh-pico/archive/refs/tags/$ZP_VERSION.tar.gz"
    echo "$ZP_SHA256  $WS/zenoh-pico.tar.gz" | sha256sum -c --quiet -
    tar -xzf "$WS/zenoh-pico.tar.gz" -C "$ZP_DIR" --strip-components=1
    rm -f "$WS/zenoh-pico.tar.gz"
    touch "$ZP_DIR/.airoxr-$ZP_VERSION"
fi

if [ "$WITH_SDK" = 1 ]; then
    sdk_ver="$(cat zephyr/SDK_VERSION)"
    if [ -f "$HOME/zephyr-sdk-$sdk_ver/sdk_version" ]; then
        echo "zephyr-setup: Zephyr SDK $sdk_ver already in $HOME/zephyr-sdk-$sdk_ver"
    else
        west sdk install -t arm-zephyr-eabi
    fi
fi

echo "zephyr-setup: workspace ready at $WS (Zephyr $REV)"
