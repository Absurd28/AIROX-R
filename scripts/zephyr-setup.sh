#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Create a pinned Zephyr workspace outside the repository, for building and
# testing Core as a Zephyr module. Used both locally and in CI.
#
#   scripts/zephyr-setup.sh [--sdk] [--esp32s3]
#
# --esp32s3 also fetches hal_espressif, the ESP32-S3 toolchain (with --sdk)
# and Espressif's QEMU (in ~/.cache/airoxr-esp-qemu), for the emulated S3.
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
WITH_ESP32S3=0
for arg in "$@"; do
    case "$arg" in
        --sdk) WITH_SDK=1 ;;
        --esp32s3) WITH_ESP32S3=1 ;;
        *) echo "zephyr-setup: unknown option $arg" >&2; exit 2 ;;
    esac
done
if [ "$WITH_ESP32S3" = 1 ]; then
    # mbedtls and tf-psa-crypto: Zephyr's ESP32 Wi-Fi driver selects mbedTLS
    # (the Wi-Fi build of apps/base_controller, compiled in CI).
    MODULES+=(hal_espressif mcuboot mbedtls tf-psa-crypto)
fi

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
    if [ "$WITH_ESP32S3" = 1 ] && [ ! -d "$HOME/zephyr-sdk-$sdk_ver/gnu/xtensa-espressif_esp32s3_zephyr-elf" ]; then
        # Adds the toolchain to the SDK installed above.
        west sdk install -t xtensa-espressif_esp32s3_zephyr-elf
    fi
fi

if [ "$WITH_ESP32S3" = 1 ]; then
    # Zephyr's Espressif build makes its images with esptool (hal_espressif
    # asks for 5.3.0 or newer).
    python -m pip install -q "esptool==5.7.0"
    # MCUboot's imgtool signs the images (sysbuild, tests/integration/ota_rollback.sh).
    python -m pip install -q "cryptography==51.0.1" "click==8.5.1" "intelhex==2.3.0"
    # Espressif's QEMU fork, which boots Zephyr on an ESP32-S3 (no Wi-Fi).
    EQ_TAG=esp-develop-9.2.2-20261109
    EQ_FILE=qemu-xtensa-softmmu-esp_develop_9.2.2_20261109-x86_64-linux-gnu.tar.xz
    EQ_SHA256=fbc3bffa9fa71192847969a627a584aabe2e86d85bed4902a096ff06c2b8a815
    EQ_DIR="${AIROXR_ESP_QEMU_DIR:-$HOME/.cache/airoxr-esp-qemu}"
    if [ ! -f "$EQ_DIR/.airoxr-$EQ_TAG" ]; then
        rm -rf "$EQ_DIR" && mkdir -p "$EQ_DIR"
        curl -sSLf -o "$EQ_DIR/$EQ_FILE" "https://github.com/espressif/qemu/releases/download/$EQ_TAG/$EQ_FILE"
        echo "$EQ_SHA256  $EQ_DIR/$EQ_FILE" | sha256sum -c --quiet -
        tar -xJf "$EQ_DIR/$EQ_FILE" -C "$EQ_DIR"
        rm -f "$EQ_DIR/$EQ_FILE"
        touch "$EQ_DIR/.airoxr-$EQ_TAG"
    fi
    echo "zephyr-setup: Espressif QEMU in $EQ_DIR/qemu/bin"
fi

echo "zephyr-setup: workspace ready at $WS (Zephyr $REV)"
