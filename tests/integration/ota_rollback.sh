#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 2c check: install firmware over the bus, with MCUboot rollback, on the
# ESP32-S3 in Espressif's QEMU.
#
# apps/update_node under MCUboot (swap-using-move, Ed25519 signatures), zenohd
# with its serial link (scripts/get-zenohd.sh --serial) on the S3's UART1,
# tests/integration/bus_time.py for the S3's wall clock, and apps/update_cli
# on the host. Passes when:
#   1. an install without a token is refused (needs-token) and logged, and
#      nothing is received
#   2. a good signed image (2.0.0) installs, passes its self-test, confirms
#      itself with MCUboot, and is still running after a restart
#   3. a bad image (3.0.0, built with CONFIG_AIROXR_UPDATE_SELFTEST_FAIL)
#      installs and is test-booted once; it does not confirm itself, and
#      MCUboot puts 2.0.0 back, which is running and on the bus again
#   4. an image signed with another key (4.0.0) is refused by MCUboot: it
#      never runs, and 2.0.0 keeps running
#
#   tests/integration/ota_rollback.sh [host-build-dir]
#
# The MCUboot signing keys and the operator key are made for this run, in its
# temporary directory; nothing secret is kept. QEMU runs here directly rather
# than through west's run target, so that one flash file lasts across the
# board's restarts, each of which is a power cycle (see power_on below).
# Needs: a host build with the Zenoh transport (default build/edge-host, with
# apps/update_cli), python with requirements-dev.txt and eclipse-zenoh
# (AIROXR_PYTHON, default python3), scripts/zephyr-setup.sh --sdk --esp32s3,
# and scripts/get-zenohd.sh --serial.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
airoxr_use_esp32s3
BUILD="${1:-$AIROXR_REPO/build/edge-host}"
PY="${AIROXR_PYTHON:-python3}"
CLI="$BUILD/apps/update_cli/update_cli"
QEMU="$ESPRESSIF_QEMU_PATH/qemu-system-xtensa"
IMGTOOL="$AIROXR_WS/bootloader/mcuboot/scripts/imgtool.py"
PORT="${AIROXR_TEST_PORT:-7447}"
LOCATOR="tcp/127.0.0.1:$PORT"
LOGS="$(mktemp -d)"
export AIROXR_ZENOH_LOCATOR="$LOCATOR"

QEMU_PID=""
ZENOHD_PID=""
TIME_PID=""
cleanup() {
    [ -n "$QEMU_PID" ] && kill -- "-$QEMU_PID" 2>/dev/null || true
    for pid in $ZENOHD_PID $TIME_PID; do kill "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
}
trap cleanup EXIT

say() { echo "ota_rollback: $*"; }
fail() {
    say "FAIL: $*"
    say "board console (last 40 lines):"
    cat "$LOGS"/board-*.log 2>/dev/null | grep -av "(boot): \(IROM\|DROM\|DRAM\|IRAM\|RTC_RAM\)" | tail -40 || true
    say "logs in $LOGS"
    exit 1
}

for tool in "$CLI" "$QEMU" "$AIROXR_ZENOHD_SERIAL" "$IMGTOOL"; do
    [ -x "$tool" ] || [ -f "$tool" ] || fail "missing $tool"
done

# --- keys and images ---------------------------------------------------------
"$PY" "$IMGTOOL" keygen -k "$LOGS/mcuboot.pem" -t ed25519
"$PY" "$IMGTOOL" keygen -k "$LOGS/other.pem" -t ed25519
OP_KEY="$("$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen --out "$LOGS/operator.key" | tail -1 | tr -d '[:space:]')"

SRC="$(airoxr_src)"
# build VERSION SIGNING_KEY [extra -D args]: apps/update_node and MCUboot.
build() {
    local v="$1" key="$2" dir="$HOME/.cache/airoxr-ota-$1"
    shift 2
    say "building update_node $v"
    (cd "$AIROXR_WS" && west build --pristine always --sysbuild -b "$AIROXR_PING_BOARD" -d "$dir" \
        "$SRC/apps/update_node" -- \
        -DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE="\"$key\"" \
        -DCONFIG_AIROXR_UPDATE_VERSION="\"$v\"" \
        -DCONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION="\"$v+0\"" \
        -DCONFIG_AIROXR_UPDATE_OPERATOR_KEY="\"$OP_KEY\"" "$@") > "$LOGS/build-$v.log" 2>&1 || {
        tail -40 "$LOGS/build-$v.log"
        fail "update_node $v did not build"
    }
}
build 1.0.0 "$LOGS/mcuboot.pem"
build 2.0.0 "$LOGS/mcuboot.pem"
build 3.0.0 "$LOGS/mcuboot.pem" -DCONFIG_AIROXR_UPDATE_SELFTEST_FAIL=y
build 4.0.0 "$LOGS/other.pem"
image() { echo "$HOME/.cache/airoxr-ota-$1/update_node/zephyr/zephyr.signed.bin"; }

# --- the board, the router and the clock -------------------------------------
# Every restart of the board is a power cycle: a fresh QEMU process on the same
# flash file. Espressif's QEMU (esp-develop-9.2.2-20261109) does not boot an
# app whose flash layout differs from the one that ran before inside the same
# QEMU process, after any reset (the chip's own, or QEMU's system_reset): it
# stops after MCUboot jumps to it. A fresh process boots the same flash file.
# So once the board has written its boot request and says it is restarting,
# this script powers it off before its own reset, and on again. MCUboot then
# swaps, tests, reverts or refuses on its own, as it would on a chip.
# The factory image: MCUboot and 1.0.0, merged into one 8 MB flash file.
cp "$HOME/.cache/airoxr-ota-1.0.0/update_node/zephyr/flash_image.bin" "$LOGS/flash.bin"
MON="$LOGS/qemu-mon.sock"
BOOTS=0
monitor() {
    python3 -c 'import socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall(sys.argv[2].encode() + b"\n")
s.close()' "$MON" "$1"
}
# The board's UART1 is a new pty each time, so the router and the clock source
# start with it.
power_on() {
    BOOTS=$((BOOTS + 1))
    local log="$LOGS/board-$BOOTS.log" pty=""
    rm -f "$MON"
    setsid "$QEMU" -nographic -machine esp32s3 -drive "file=$LOGS/flash.bin,if=mtd,format=raw" -S \
        -monitor "unix:$MON,server,nowait" -serial mon:stdio -serial pty < /dev/null > "$log" 2>&1 &
    QEMU_PID=$!
    for _ in $(seq 100); do
        pty="$(grep -aEo "/dev/pts/[0-9]+ \(label serial1\)" "$log" | head -1 | cut -d' ' -f1 || true)"
        [ -n "$pty" ] && [ -S "$MON" ] && break
        sleep 0.1
    done
    [ -n "$pty" ] || fail "QEMU gave UART1 no pty"
    "$AIROXR_ZENOHD_SERIAL" --listen "$LOCATOR" --listen "serial/$pty#baudrate=$AIROXR_S3_BAUD" \
        --no-multicast-scouting --cfg 'scouting/gossip/enabled:false' > "$LOGS/zenohd-$BOOTS.log" 2>&1 &
    ZENOHD_PID=$!
    airoxr_wait_port "$PORT" || fail "zenohd did not start"
    "$PY" "$AIROXR_REPO/tests/integration/bus_time.py" --connect "$LOCATOR" > "$LOGS/bus_time-$BOOTS.log" 2>&1 &
    TIME_PID=$!
    airoxr_s3_wait_router "$LOGS/zenohd-$BOOTS.log" || fail "zenohd is not on the S3's UART"
    monitor cont
}
power_off() {
    kill -- "-$QEMU_PID" 2>/dev/null || true
    kill "$ZENOHD_PID" "$TIME_PID" 2>/dev/null || true
    wait "$QEMU_PID" "$ZENOHD_PID" "$TIME_PID" 2>/dev/null || true
    QEMU_PID=""
}
power_cycle() {
    say "power-cycling the board"
    power_off
    power_on
}

# wait_console PATTERN COUNT SECONDS: the console has shown PATTERN COUNT
# times, over all boots.
wait_console() {
    for _ in $(seq $(($3 * 5))); do
        [ "$(cat "$LOGS"/board-*.log | grep -ac -- "$1" || true)" -ge "$2" ] && return 0
        sleep 0.2
    done
    return 1
}
# expect_status VERSION: /update/status says VERSION is running, confirmed.
expect_status() {
    "$CLI" status 3 > "$LOGS/status.log" 2>&1 || fail "no /update/status from the board"
    tail -1 "$LOGS/status.log"
    grep -q "version=$1 confirmed=yes" <(tail -1 "$LOGS/status.log") ||
        fail "expected $1, confirmed, on /update/status"
}
token_for() {
    local hash
    hash="$("$CLI" hash "$1")"
    "$PY" "$AIROXR_REPO/scripts/airoxr-token.py" sign --key "$LOGS/operator.key" --key-id 1 \
        --action update/install --target "$hash" --ttl 300
}
# install IMAGE [TOKEN]: update_cli's exit code.
install() {
    local rc=0
    "$CLI" install "$@" > "$LOGS/install.log" 2>&1 || rc=$?
    sed 's/^/  /' "$LOGS/install.log"
    return "$rc"
}

power_on
wait_console "update_node: ready, version 1.0.0" 1 90 || fail "1.0.0 did not start"
say "1.0.0 is running"
expect_status 1.0.0

# --- 1. no token -------------------------------------------------------------
say "check 1: install 2.0.0 without a token"
rc=0
install "$(image 2.0.0)" || rc=$?
[ "$rc" -eq 3 ] || fail "expected a refusal (exit 3), got exit $rc"
grep -q "refused: needs-token" "$LOGS/install.log" || fail "not refused for needs-token"
hash2="$("$CLI" hash "$(image 2.0.0)")"
wait_console "log: confirm update/install $hash2 needs-token" 1 5 || fail "the refusal was not logged"
grep -q "received=0" "$LOGS/install.log" || fail "the node received image bytes"
say "check 1 passed: refused (needs-token) and logged"

# --- 2. a good image ---------------------------------------------------------
say "check 2: install 2.0.0 with a token"
install "$(image 2.0.0)" "$(token_for "$(image 2.0.0)")" || fail "the install did not complete"
power_cycle
wait_console "update_node: version 2.0.0, not confirmed (test boot)" 1 120 || fail "2.0.0 was not test-booted"
wait_console "update_node: self-test passed, image confirmed" 1 90 || fail "2.0.0 did not confirm itself"
wait_console "update_node: ready, version 2.0.0" 1 30 || fail "2.0.0 is not ready"
expect_status 2.0.0
power_cycle
wait_console "update_node: version 2.0.0, confirmed" 1 120 || fail "2.0.0 did not survive the restart"
wait_console "update_node: ready, version 2.0.0" 2 90 || fail "2.0.0 is not ready after the restart"
expect_status 2.0.0
say "check 2 passed: 2.0.0 installed, confirmed itself, and stayed after a restart"

# --- 3. a bad image ----------------------------------------------------------
say "check 3: install 3.0.0, whose self-test fails"
install "$(image 3.0.0)" "$(token_for "$(image 3.0.0)")" || fail "the install did not complete"
power_cycle
wait_console "update_node: version 3.0.0, not confirmed (test boot)" 1 120 || fail "3.0.0 was not test-booted"
wait_console "update_node: self-test failed" 1 120 || fail "3.0.0's self-test did not fail"
wait_console "update_node: restarting (not confirming" 1 10 || fail "3.0.0 did not restart"
power_cycle
wait_console "update_node: ready, version 2.0.0" 3 180 || fail "MCUboot did not put 2.0.0 back"
if cat "$LOGS"/board-*.log | grep -aq "update_node: ready, version 3.0.0"; then
    fail "3.0.0 got to ready"
fi
expect_status 2.0.0
say "check 3 passed: 3.0.0 was tested once and reverted; 2.0.0 is back on the bus"

# --- 4. a bad signature ------------------------------------------------------
say "check 4: install 4.0.0, signed with another key"
install "$(image 4.0.0)" "$(token_for "$(image 4.0.0)")" || fail "the install did not complete"
power_cycle
wait_console "update_node: ready, version 2.0.0" 4 180 || fail "2.0.0 is not running after the restart"
if cat "$LOGS"/board-*.log | grep -aq "update_node: version 4.0.0"; then
    fail "MCUboot ran 4.0.0"
fi
expect_status 2.0.0
say "check 4 passed: MCUboot refused 4.0.0; 2.0.0 kept running"

say "passed (zephyr, esp32s3, MCUboot)"
