#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 1 two-tier check: a Zephyr node (ping_zephyr, a Cortex-M3 in QEMU) and a
# Linux node (pong_linux) exchange typed messages through a Zenoh router.
# Passes when the Zephyr node gets 10 pongs that match its 10 pings.
#
#   tests/integration/two_tier.sh [--esp32s3] [host-build-dir]   (default: build/edge-host)
#
# --esp32s3 runs ping_zephyr on the ESP32-S3 in Espressif's QEMU instead,
# linked to the router over its UART1 (scripts/get-zenohd.sh --serial).
#
# Needs: a configured host build with the Zenoh transport (edge, server or
# air), scripts/zephyr-setup.sh (Zephyr workspace with zenoh-pico) and
# scripts/get-zenohd.sh. Environment: AIROXR_TEST_PORT (default 7447),
# AIROXR_ZENOHD, AIROXR_ZEPHYR_WS.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
if [ "${1:-}" = "--esp32s3" ]; then
    airoxr_use_esp32s3
    shift
fi
BUILD="${1:-$AIROXR_REPO/build/edge-host}"
ZENOHD="${AIROXR_ZENOHD:-$HOME/.cache/airoxr-zenohd/zenohd}"
PORT="${AIROXR_TEST_PORT:-7447}"
LOCATOR="tcp/127.0.0.1:$PORT"
GUEST_LOCATOR="tcp/$AIROXR_GUEST_HOST:$PORT"
SERIAL_LISTEN=()
if [ "$AIROXR_TARGET" = esp32s3 ]; then
    ZENOHD="$AIROXR_ZENOHD_SERIAL"
    GUEST_LOCATOR="$AIROXR_S3_LOCATOR"
fi
LOGS="$(mktemp -d)"

pids=()
cleanup() {
    airoxr_stop_ping
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
}
trap cleanup EXIT

say() { echo "two_tier: $*"; }

say "building pong_linux in $BUILD"
{ cmake "$BUILD" && cmake --build "$BUILD" --target pong_linux; } > "$LOGS/pong-build.log" 2>&1 || {
    cat "$LOGS/pong-build.log"; exit 1; }
PONG="$BUILD/apps/pong_linux/pong_linux"

say "building ping_zephyr for $AIROXR_PING_BOARD (router $GUEST_LOCATOR)"
airoxr_build_ping "$GUEST_LOCATOR" "$LOGS/ping-build.log"

if [ "$AIROXR_TARGET" = esp32s3 ]; then
    say "booting the ESP32-S3 in QEMU, paused"
    airoxr_s3_start "$AIROXR_PING_BUILD" "$LOGS/ping.log"
    SERIAL_LISTEN=(--listen "serial/$AIROXR_S3_PTY#baudrate=$AIROXR_S3_BAUD")
    say "UART1 is $AIROXR_S3_PTY"
fi

say "starting zenohd on $LOCATOR ${SERIAL_LISTEN[*]}"
"$ZENOHD" --listen "$LOCATOR" "${SERIAL_LISTEN[@]}" --no-multicast-scouting > "$LOGS/zenohd.log" 2>&1 &
pids+=($!)
airoxr_wait_port "$PORT" || { say "zenohd did not start"; cat "$LOGS/zenohd.log"; exit 1; }

"$PONG" "$LOCATOR" 10 > "$LOGS/pong.log" 2>&1 &
pong_pid=$!
pids+=($pong_pid)
for _ in $(seq 100); do
    grep -q "ready" "$LOGS/pong.log" && break
    sleep 0.1
done

say "running ping_zephyr in QEMU"
if [ "$AIROXR_TARGET" = esp32s3 ]; then
    airoxr_s3_wait_router "$LOGS/zenohd.log" || { tail -20 "$LOGS/zenohd.log"; exit 1; }
    airoxr_s3_continue
else
    airoxr_run_ping "$LOGS/ping.log"
fi
result=""
for _ in $(seq 600); do
    result="$(grep -aEo "ping_zephyr: (PASS|FAIL)[^\r]*" "$LOGS/ping.log" | head -1 || true)"
    [ -n "$result" ] && break
    sleep 0.1
done

echo "--- ping_zephyr ---"; grep -a "ping_zephyr" "$LOGS/ping.log" | head -20 || true
echo "--- pong_linux ---"; cat "$LOGS/pong.log"
pong_status=0
for _ in $(seq 50); do kill -0 "$pong_pid" 2>/dev/null || break; sleep 0.1; done
if kill -0 "$pong_pid" 2>/dev/null; then pong_status=1; else wait "$pong_pid" || pong_status=$?; fi

if [[ "$result" == "ping_zephyr: PASS 10/10"* ]] && [ "$pong_status" = 0 ]; then
    say "PASS (10 pings, 10 matching pongs)"
    exit 0
fi
say "FAIL (${result:-no result from ping_zephyr}; pong_linux exit $pong_status)"
echo "--- zenohd ---"; tail -20 "$LOGS/zenohd.log"
exit 1
