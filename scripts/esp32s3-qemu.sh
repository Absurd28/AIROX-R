#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# The ESP32-S3 Nano in Espressif's QEMU (esp32s3_devkitc/esp32s3/procpu/qemu).
# QEMU emulates the S3's UARTs, timers, flash and RNG, but not Wi-Fi, PWM
# (LEDC) or the pulse counter; its GPIO model ignores outputs and reads inputs
# as 0, and its timing is not real time.
#
#   scripts/esp32s3-qemu.sh test
#       Build Core's Zephyr tests for the S3 with twister, then boot each image
#       in QEMU and wait for its ztest result. Twister only builds for this
#       board (its board file has no simulator entry), so this runs them.
#   scripts/esp32s3-qemu.sh run BUILD_DIR LOG [SECONDS]
#       Boot one west build directory in QEMU in the background, output to LOG.
#       Prints the process group id; stop it with: kill -- -<id>
#
# Needs scripts/zephyr-setup.sh --sdk --esp32s3 first.
# Environment:
#   AIROXR_ZEPHYR_WS      Zephyr workspace (default: ~/.cache/airoxr-zephyr)
#   AIROXR_ESP_QEMU_DIR   Espressif QEMU (default: ~/.cache/airoxr-esp-qemu)
#   AIROXR_S3_TIMEOUT     seconds to wait for each test image (default: 300)
#   QEMU_EXTRA_FLAGS      extra QEMU arguments, read by Zephyr's run target
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WS="${AIROXR_ZEPHYR_WS:-$HOME/.cache/airoxr-zephyr}"
EQ_DIR="${AIROXR_ESP_QEMU_DIR:-$HOME/.cache/airoxr-esp-qemu}"
BOARD=esp32s3_devkitc/esp32s3/procpu/qemu
export ESPRESSIF_QEMU_PATH="$EQ_DIR/qemu/bin"
export ZEPHYR_BASE="$WS/zephyr"

if [ ! -x "$ESPRESSIF_QEMU_PATH/qemu-system-xtensa" ]; then
    echo "esp32s3-qemu: no Espressif QEMU in $EQ_DIR; run scripts/zephyr-setup.sh --sdk --esp32s3" >&2
    exit 1
fi
# A missing shared library shows up here, not as Zephyr's "QEMU not found".
if ! "$ESPRESSIF_QEMU_PATH/qemu-system-xtensa" -machine help | grep -q "^esp32s3 "; then
    echo "esp32s3-qemu: $ESPRESSIF_QEMU_PATH/qemu-system-xtensa cannot run the esp32s3 machine" >&2
    exit 1
fi

# Start QEMU for build directory $1, output to $2, in a new process group.
start_qemu() {
    (cd "$WS" && exec setsid west build -d "$1" -t run) > "$2" 2>&1 < /dev/null &
    echo $!
}

stop_qemu() {
    kill -- "-$1" 2>/dev/null || true
    wait "$1" 2>/dev/null || true
}

case "${1:-}" in
    run)
        [ $# -ge 3 ] || { echo "usage: $0 run BUILD_DIR LOG [SECONDS]" >&2; exit 2; }
        pgid="$(start_qemu "$2" "$3")"
        if [ -n "${4:-}" ]; then
            sleep "$4"
            stop_qemu "$pgid"
        else
            echo "$pgid"
        fi
        ;;
    test)
        out="$HOME/.cache/airoxr-twister-out"
        "$REPO/scripts/zephyr-test.sh" -p "$BOARD" --build-only
        mapfile -t images < <(find "$out" -path "*esp32s3*" -name flash_image.bin | sort)
        [ ${#images[@]} -gt 0 ] || { echo "esp32s3-qemu: twister built no S3 images" >&2; exit 1; }
        limit="${AIROXR_S3_TIMEOUT:-300}"
        failed=0
        for image in "${images[@]}"; do
            build="$(dirname "$(dirname "$image")")"
            name="$(basename "$build")"
            log="$build/qemu.log"
            pgid="$(start_qemu "$build" "$log")"
            result=timeout
            for _ in $(seq "$limit"); do
                if grep -aq "PROJECT EXECUTION SUCCESSFUL" "$log"; then result=passed; break; fi
                if grep -aq "PROJECT EXECUTION FAILED" "$log"; then result=failed; break; fi
                if ! kill -0 "$pgid" 2>/dev/null; then result=exited; break; fi
                sleep 1
            done
            stop_qemu "$pgid"
            cases="$(grep -ac "^ PASS - " "$log" || true)"
            skipped="$(grep -ac "^ SKIP - " "$log" || true)"
            echo "esp32s3-qemu: $name: $result ($cases test cases passed, $skipped skipped)"
            if [ "$result" != passed ]; then
                failed=1
                tail -40 "$log"
            fi
        done
        exit "$failed"
        ;;
    *)
        echo "usage: $0 test | run BUILD_DIR LOG [SECONDS]" >&2
        exit 2
        ;;
esac
