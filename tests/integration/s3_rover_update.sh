#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 4 check (part): the ESP32-S3 rover takes its own firmware updates.
#
# base_controller under MCUboot with CONFIG_AIROXR_BASE_UPDATES, in
# Espressif's QEMU, driving the MuJoCo rover; the robot's router (zenohd on
# TCP) with a serial router per boot on the S3's UART1; bus_time.py for the
# S3's clock; apps/update_cli and teleop_cli on the host. Passes when:
#   1. the factory image (1.0.0) runs and reports itself confirmed
#   2. an install without a token is refused (needs-token) and logged
#   3. 2.0.0 with its token installs; after the restart MCUboot test-boots
#      it, its self-test passes and it confirms itself
#   4. 3.0.0, whose self-test fails, is test-booted once, does not confirm
#      itself, and MCUboot puts 2.0.0 back
#   5. 2.0.0 still drives: armed by a signed token, the rover moves
#
#   tests/integration/s3_rover_update.sh [--keep DIR] [host-build-dir]
#
# --keep DIR leaves the keys and images there for fleet_rollout.sh
# (AIROXR_ROVER_IMAGES), so CI builds them once: the factory flash (1.0.0),
# 2.0.0, and 3.0.0 and 4.0.0 whose self-tests fail. The keys are made for this
# run; none is kept in the repository.
# Needs: as ota_rollback.sh, plus python with requirements-sim.txt.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
airoxr_use_esp32s3
KEEP=""
if [ "${1:-}" = "--keep" ]; then
    KEEP="$2"
    shift 2
fi
BUILD="${1:-$AIROXR_REPO/build/edge-host}"
PY="${AIROXR_PYTHON:-python3}"
CLI="$BUILD/apps/update_cli/update_cli"
TELEOP="$BUILD/apps/teleop_cli/teleop_cli"
IMGTOOL="$AIROXR_WS/bootloader/mcuboot/scripts/imgtool.py"
# The serial build is a full zenohd too, and the only one the S3 job has.
ZENOHD="${AIROXR_ZENOHD:-$AIROXR_ZENOHD_SERIAL}"
PORT="${AIROXR_TEST_PORT:-7447}"
LOCATOR="tcp/127.0.0.1:$PORT"
LOGS="$(mktemp -d)"
export AIROXR_ZENOH_LOCATOR="$LOCATOR"

pids=()
BOARD_PID=""
cleanup() {
    [ -n "$BOARD_PID" ] && kill "$BOARD_PID" 2>/dev/null && wait "$BOARD_PID" 2>/dev/null
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
}
trap cleanup EXIT

say() { echo "s3_rover_update: $*"; }
fail() {
    say "FAILED: $*"
    say "board console (last 40 lines):"
    cat "$LOGS"/board/board-*.log 2>/dev/null | grep -av "(boot): \(IROM\|DROM\|DRAM\|IRAM\|RTC_RAM\)" | tail -40 || true
    say "logs in $LOGS"
    exit 1
}
console() { airoxr_s3_console "$LOGS/board" "$@"; }
expect_status() {
    "$CLI" status 4 > "$LOGS/status.log" 2>&1 || fail "no /update/status from the rover"
    tail -1 "$LOGS/status.log"
    grep -q "version=$1 confirmed=yes" <(tail -1 "$LOGS/status.log") ||
        fail "expected $1, confirmed, on /update/status"
}
token_for() {
    "$PY" "$AIROXR_REPO/scripts/airoxr-token.py" sign --key "$LOGS/operator.key" --key-id 1 \
        --action update/install --target "$("$CLI" hash "$1")" --ttl 300
}
install() {
    local rc=0
    "$CLI" install "$@" > "$LOGS/install.log" 2>&1 || rc=$?
    sed 's/^/  /' "$LOGS/install.log"
    return "$rc"
}
pose() { "$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$LOCATOR"; }

for tool in "$ZENOHD" "$AIROXR_ZENOHD_SERIAL" "$IMGTOOL" "$ESPRESSIF_QEMU_PATH/qemu-system-xtensa"; do
    [ -f "$tool" ] || fail "missing $tool"
done
say "building update_cli and teleop_cli in $BUILD"
{ cmake "$BUILD" && cmake --build "$BUILD" --target update_cli teleop_cli; } \
    > "$LOGS/build.log" 2>&1 || { cat "$LOGS/build.log"; exit 1; }

# --- keys and images ---------------------------------------------------------
"$PY" "$IMGTOOL" keygen -k "$LOGS/mcuboot.pem" -t ed25519
"$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen --out "$LOGS/operator.key" > "$LOGS/operator.pub"
OP_KEY="$(tail -1 "$LOGS/operator.pub" | tr -d '[:space:]')"
rover() { echo "$HOME/.cache/airoxr-rover-$1"; }
image() { echo "$(rover "$1")/base_controller/zephyr/zephyr.signed.bin"; }
VERSIONS=(1.0.0 2.0.0 3.0.0)
[ -n "$KEEP" ] && VERSIONS+=(4.0.0)  # fleet_rollout.sh's second-stage failure
for v in "${VERSIONS[@]}"; do
    say "building the rover's firmware $v"
    extra=()
    case "$v" in 3.0.0 | 4.0.0) extra=(-DCONFIG_AIROXR_UPDATE_SELFTEST_FAIL=y) ;; esac
    airoxr_s3_build_rover "$(rover "$v")" "$v" "$LOGS/mcuboot.pem" "$OP_KEY" "$LOGS/build-$v.log" \
        "${extra[@]}" || fail "the rover's firmware $v did not build"
done
say "image sizes: $(stat -c %s "$(image 2.0.0)") bytes (2.0.0)"
if [ -n "$KEEP" ]; then
    mkdir -p "$KEEP"
    cp "$LOGS/mcuboot.pem" "$LOGS/operator.key" "$LOGS/operator.pub" "$KEEP/"
    cp "$(rover 1.0.0)/base_controller/zephyr/flash_image.bin" "$KEEP/s3-flash-1.0.0.bin"
    for v in 2.0.0 3.0.0 4.0.0; do cp "$(image "$v")" "$KEEP/s3-$v.bin"; done
    say "keys and images kept in $KEEP"
fi

# --- the robot: its router, the simulator, the clock, the board --------------
"$ZENOHD" --listen "$LOCATOR" --no-multicast-scouting --cfg 'scouting/gossip/enabled:false' \
    > "$LOGS/zenohd.log" 2>&1 &
pids+=($!)
airoxr_wait_port "$PORT" || fail "zenohd did not start"
"$PY" "$AIROXR_REPO/sim/airoxr_sim.py" --connect "$LOCATOR" > "$LOGS/sim.log" 2>&1 &
pids+=($!)
pose > /dev/null || fail "no pose from the simulator"
"$PY" "$AIROXR_REPO/tests/integration/bus_time.py" --connect "$LOCATOR" > "$LOGS/bus_time.log" 2>&1 &
pids+=($!)
mkdir -p "$LOGS/board"
cp "$(rover 1.0.0)/base_controller/zephyr/flash_image.bin" "$LOGS/flash.bin"
airoxr_s3_rover_board "$LOGS/flash.bin" "$LOGS/board" "$LOCATOR" &
BOARD_PID=$!

say "1. the factory image (1.0.0) runs"
console "base_controller: ready on .* version 1.0.0" 1 180 || fail "1.0.0 did not start"
expect_status 1.0.0

say "2. no token: refused"
rc=0; install "$(image 2.0.0)" || rc=$?
[ "$rc" = 3 ] || fail "an install without a token was not refused (exit $rc)"
grep -q "refused: needs-token" "$LOGS/install.log" || fail "not refused for needs-token"
console "log: confirm update/install .* needs-token" 1 10 || fail "the refusal is not logged"

say "3. 2.0.0 with its token: test-booted, self-tested, confirmed"
install "$(image 2.0.0)" "$(token_for "$(image 2.0.0)")" || fail "2.0.0 was not installed"
console "base_controller: version 2.0.0, not confirmed (test boot)" 1 180 || fail "2.0.0 was not test-booted"
console "base_controller: self-test passed, image confirmed" 1 120 || fail "2.0.0 did not confirm itself"
console "base_controller: ready on .* version 2.0.0" 1 30 || fail "2.0.0 is not ready"
expect_status 2.0.0

say "4. 3.0.0 fails its self-test: MCUboot puts 2.0.0 back"
install "$(image 3.0.0)" "$(token_for "$(image 3.0.0)")" || fail "3.0.0 was not sent"
console "base_controller: version 3.0.0, not confirmed (test boot)" 1 180 || fail "3.0.0 was not test-booted"
console "base_controller: self-test failed" 1 120 || fail "3.0.0's self-test did not fail"
console "base_controller: ready on .* version 2.0.0" 2 240 || fail "MCUboot did not put 2.0.0 back"
if cat "$LOGS"/board/board-*.log | grep -aq "base_controller: ready on .* version 3.0.0"; then
    fail "3.0.0 got to ready"
fi
expect_status 2.0.0

say "5. 2.0.0 still drives"
arm_token="$("$PY" "$AIROXR_REPO/scripts/airoxr-token.py" sign --key "$LOGS/operator.key" \
    --key-id 1 --action base/arm --target base --ttl 60)"
"$TELEOP" arm "$arm_token" >> "$LOGS/teleop.log" 2>&1 || fail "arming was refused"
p0="$(pose)"
"$TELEOP" drive 0.3 0 2 >> "$LOGS/teleop.log" 2>&1 || fail "the drive command failed"
sleep 1
p1="$(pose)"
d="$("$PY" -c 'import math,sys
a=list(map(float,sys.argv[1].split())); b=list(map(float,sys.argv[2].split()))
print("%.3f" % math.hypot(b[0]-a[0], b[1]-a[1]))' "$p0" "$p1")"
"$PY" -c 'import sys; sys.exit(0 if float(sys.argv[1]) > 0.2 else 1)' "$d" ||
    fail "the rover moved only $d m"
say "moved $d m"

say "PASSED (5 of 5)"
