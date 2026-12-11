#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 2b check: Nano Lite's node on the bus, on the host.
#
# zenohd, apps/nano_node (by default the nano-coop-host build: no threads,
# single-threaded zenoh-pico, as on the ESP8266) and apps/teleop_cli.
# /diagnostics is decoded by tests/integration/nano_diag.py with rosbags'
# ROS 2 types. Passes when:
#   1. 10 /diagnostics messages arrive within 10 +/- 2 s, none more than 2 s apart
#   2. disarmed, an LED command is refused, logged, and the LED stays off
#   3. tokens for the wrong action, or expired, are refused
#   4. a good token arms it; the LED turns on, and /diagnostics reads it back
#   5. after disarming, a replay of that token is refused, and so is the LED
#
#   tests/integration/nano_bus.sh [host-build-dir]
#
# Needs: a host build with the Zenoh transport (default build/nano-coop-host),
# python with requirements-sim.txt and requirements-dev.txt (AIROXR_PYTHON,
# default python3), and scripts/get-zenohd.sh.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
BUILD="${1:-$AIROXR_REPO/build/nano-coop-host}"
PY="${AIROXR_PYTHON:-python3}"
ZENOHD="${AIROXR_ZENOHD:-$HOME/.cache/airoxr-zenohd/zenohd}"
PORT="${AIROXR_TEST_PORT:-7447}"
LOCATOR="tcp/127.0.0.1:$PORT"
LOGS="$(mktemp -d)"
export AIROXR_ZENOH_LOCATOR="$LOCATOR"

pids=()
cleanup() {
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
}
trap cleanup EXIT

say() { echo "nano_bus: $*"; }
fail() {
    say "FAILED: $*"
    for f in "$LOGS"/nano.log "$LOGS"/teleop.log; do
        [ -f "$f" ] && { echo "--- $f"; tail -40 "$f"; }
    done
    exit 1
}
logged() { grep -aq "log: $1" "$LOGS/nano.log"; }
teleop() { "$TELEOP" "$@" >> "$LOGS/teleop.log" 2>&1; }
diag() { "$PY" "$AIROXR_REPO/tests/integration/nano_diag.py" --connect "$LOCATOR" "$@"; }
token() {
    "$PY" "$AIROXR_REPO/scripts/airoxr-token.py" sign --key "$LOGS/operator.key" --key-id 1 \
        --action "${1:-nano/arm}" --target nano --ttl "${2:-60}"
}

say "building nano_node and teleop_cli in $BUILD"
{ cmake "$BUILD" && cmake --build "$BUILD" --target nano_node teleop_cli; } \
    > "$LOGS/build.log" 2>&1 || { cat "$LOGS/build.log"; exit 1; }
TELEOP="$BUILD/apps/teleop_cli/teleop_cli"

say "making an operator key"
"$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen --out "$LOGS/operator.key" > "$LOGS/operator.pub"

say "starting zenohd on $LOCATOR"
"$ZENOHD" --listen "$LOCATOR" --no-multicast-scouting --cfg 'scouting/gossip/enabled:false' \
    > "$LOGS/zenohd.log" 2>&1 &
pids+=($!)
airoxr_wait_port "$PORT" || fail "zenohd did not start"

say "starting nano_node"
: > "$LOGS/nano.log"
AIROXR_OPERATOR_KEY="$(cat "$LOGS/operator.pub")" "$BUILD/apps/nano_node/linux/nano_node" \
    > "$LOGS/nano.log" 2>&1 &
pids+=($!)
for _ in $(seq 100); do
    grep -aq "nano_node: ready" "$LOGS/nano.log" && break
    grep -aq "nano_node: refused\|cannot" "$LOGS/nano.log" && fail "nano_node did not start"
    sleep 0.1
done
grep -aq "nano_node: ready" "$LOGS/nano.log" || fail "nano_node is not ready"

say "1. /diagnostics: 10 messages, one a second"
diag --quiet --timeout 20 --count 10 --within 11 --max-gap 2 --hardware-id host \
    || fail "/diagnostics"
diag --quiet --timeout 2.5 --expect led=off --expect armed=no || fail "initial state"

say "2. disarmed: the LED command is refused and the LED stays off"
teleop led on || fail "teleop led on"
sleep 0.5
logged "deny nano/led-on led not-armed" || fail "no refusal in the log"
grep -aq "^led: on" "$LOGS/nano.log" && fail "the LED turned on while disarmed"
diag --quiet --timeout 2.5 --expect led=off || fail "LED not off"
say "   refused and logged"

say "3. tokens for the wrong action, or expired, are refused"
teleop nano-arm "$(token base/arm)" || fail "teleop nano-arm (wrong action)"
teleop nano-arm "$(token nano/arm -5)" || fail "teleop nano-arm (expired)"
sleep 0.5
logged "deny nano/arm nano bad-token:wrong-action" || fail "wrong-action token not refused"
logged "deny nano/arm nano bad-token:expired" || fail "expired token not refused"
diag --quiet --timeout 2.5 --expect armed=no || fail "armed by a bad token"
say "   both refused and logged"

say "4. a good token arms it; the LED turns on and reads back on"
good="$(token)"
teleop nano-arm "$good" || fail "teleop nano-arm"
sleep 0.5
logged "allow nano/arm nano none" || fail "arming not allowed"
teleop led on || fail "teleop led on"
sleep 0.5
logged "allow nano/led-on led none" || fail "LED command not allowed"
grep -aq "^led: on" "$LOGS/nano.log" || fail "the LED did not turn on"
diag --quiet --timeout 2.5 --expect led=on --expect armed=yes || fail "read-back"
say "   armed; LED on, read back on"

say "5. disarmed again: a replayed token and the LED are refused"
teleop nano-disarm || fail "teleop nano-disarm"
sleep 0.5
logged "allow nano/disarm nano none" || fail "disarm not logged"
teleop nano-arm "$good" || fail "teleop nano-arm (replay)"
teleop led off || fail "teleop led off"
sleep 0.5
logged "deny nano/arm nano bad-token:replayed" || fail "the replayed token was not refused"
logged "deny nano/led-off led not-armed" || fail "LED command after disarm not refused"
diag --quiet --timeout 2.5 --expect armed=no --expect led=on || fail "state after disarm"
say "   replay refused; LED command refused; LED left as it was"

say "PASS"
