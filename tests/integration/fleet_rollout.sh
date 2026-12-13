#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 4 check: a fleet of two simulated rovers updated in staged rollouts.
#
# The fleet:
#   rover-linux (stage 1, the canary): apps/update_agent running
#     base_controller images (scripts/build-linux-image.sh), its own router
#     and MuJoCo rover
#   rover-s3 (stage 2): base_controller under MCUboot on the ESP32-S3 in
#     Espressif's QEMU, its own router (with a serial router per boot on the
#     S3's UART1), MuJoCo rover and bus clock
# The server: airoxr-fleet (fleet/), its own router, and the operator's
# confirmer there (scripts/airoxr-confirm.py), allowed to sign update/install
# for the releases' images only. Releases are a TUF repository whose keys are
# made for this run. Passes when:
#   1. both robots run 1.0.0
#   2. release 2.0.0: the canary installs, confirms and stays healthy through
#      its soak; then the S3 installs under MCUboot and confirms; both report
#      2.0.0 confirmed, and each still drives (armed by a signed token)
#   3. release 3.0.0, whose Linux image fails its self-test: the agent reverts
#      the canary to 2.0.0, the rollout halts, and the S3 is never asked
#   4. release 4.0.0, whose S3 image fails its self-test: the canary takes
#      4.0.0; MCUboot reverts the S3 to 2.0.0; the rollout halts; the canary
#      keeps 4.0.0
#   5. refused releases, before any robot is asked: a tampered image, an
#      expired timestamp, a repository signed by unknown keys
#   6. no operator approval: the rollout halts and nothing is installed; and
#      both robots refuse an install without a token (needs-token)
#   7. the fleet log's chain verifies, and one changed byte is reported
#
#   tests/integration/fleet_rollout.sh [host-build-dir]
#
# AIROXR_ROVER_IMAGES=DIR uses the S3 keys and images s3_rover_update.sh --keep
# left there; otherwise this builds them (about 15 minutes). Needs: what
# agent_update.sh and s3_rover_update.sh need, plus requirements-fleet.txt.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
airoxr_use_esp32s3
BUILD="${1:-$AIROXR_REPO/build/edge-host}"
PY="${AIROXR_PYTHON:-python3}"
# The serial build is a full zenohd too, and the only one the S3 job has.
ZENOHD="${AIROXR_ZENOHD:-$AIROXR_ZENOHD_SERIAL}"
CLI="$BUILD/apps/update_cli/update_cli"
TELEOP="$BUILD/apps/teleop_cli/teleop_cli"
AGENT="$BUILD/apps/update_agent/update_agent"
FLEET=("$PY" "$AIROXR_REPO/scripts/airoxr-fleet.py")
BASE_PORT="${AIROXR_TEST_PORT:-7447}"
L_PORT=$((BASE_PORT + 10)); S_PORT=$((BASE_PORT + 11)); F_PORT=$((BASE_PORT + 12))
L_LOC="tcp/127.0.0.1:$L_PORT"; S_LOC="tcp/127.0.0.1:$S_PORT"; F_LOC="tcp/127.0.0.1:$F_PORT"
LOGS="$(mktemp -d)"
IMG="${AIROXR_ROVER_IMAGES:-$LOGS/s3}"

pids=()
BOARD_PID=""
AGENT_PID=""
CONFIRM_PID=""
cleanup() {
    [ -n "$BOARD_PID" ] && kill "$BOARD_PID" 2>/dev/null && wait "$BOARD_PID" 2>/dev/null
    for pid in $AGENT_PID $CONFIRM_PID "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
}
trap cleanup EXIT

say() { echo "fleet_rollout: $*"; }
fail() {
    say "FAILED: $*"
    for f in "$LOGS"/rollout-*.log "$LOGS"/agent.log; do
        [ -f "$f" ] && { echo "--- $f (last 30 lines)"; tail -30 "$f"; }
    done
    echo "--- rover-s3 console (last 30 lines)"
    cat "$LOGS"/board/board-*.log 2>/dev/null | grep -av "(boot): \(IROM\|DROM\|DRAM\|IRAM\|RTC_RAM\)" | tail -30 || true
    say "logs in $LOGS"
    exit 1
}
s3_console() { airoxr_s3_console "$LOGS/board" "$@"; }
status_of() {  # LOCATOR -> the last /update/status line
    AIROXR_ZENOH_LOCATOR="$1" "$CLI" status 4 2>/dev/null | tail -1
}
expect_version() {  # NAME LOCATOR VERSION
    local s
    s="$(status_of "$2")"
    echo "  $1: $s"
    grep -q "version=$3 confirmed=yes" <<< "$s" || fail "$1 is not on $3, confirmed"
}
rollout() {  # N VERSION [--repo DIR] -> airoxr-fleet's exit code
    local n="$1" v="$2" repo="$LOGS/repo" rc=0
    [ "${3:-}" = "--repo" ] && repo="$4"
    "${FLEET[@]}" rollout "$v" --fleet "$LOGS/fleet.toml" --repo "$repo" \
        --trusted-root "$LOGS/repo/metadata/1.root.json" --state "$LOGS/server" \
        --log "$LOGS/fleet.jsonl" > "$LOGS/rollout-$n.log" 2>&1 || rc=$?
    grep -a "^airoxr-fleet: \(rover\|rollout\|release\)" "$LOGS/rollout-$n.log" | sed 's/^/  /'
    return "$rc"
}
start_confirmer() {  # ANSWER: the operator's confirmer, for the releases' images only
    [ -n "$CONFIRM_PID" ] && { kill "$CONFIRM_PID" 2>/dev/null; wait "$CONFIRM_PID" 2>/dev/null || true; }
    local targets=()
    for f in "$LOGS"/img/linux-* "$IMG"/s3-*.bin; do
        targets+=(--target "$("$CLI" hash "$f")")
    done
    "$PY" "$AIROXR_REPO/scripts/airoxr-confirm.py" --key "$IMG/operator.key" --key-id 1 \
        --connect "$F_LOC" --allow update/install "${targets[@]}" --ttl 300 --answer "$1" \
        >> "$LOGS/confirm.log" 2>&1 &
    CONFIRM_PID=$!
    for _ in $(seq 100); do grep -q "airoxr-confirm: ready" "$LOGS/confirm.log" && return 0; sleep 0.1; done
    fail "the confirmer did not start"
}
drives() {  # NAME LOCATOR: arm with a signed token, drive, and see the rover move
    local p0 p1 d tok
    tok="$("$PY" "$AIROXR_REPO/scripts/airoxr-token.py" sign --key "$IMG/operator.key" --key-id 1 \
        --action base/arm --target base --ttl 60)"
    AIROXR_ZENOH_LOCATOR="$2" "$TELEOP" arm "$tok" >> "$LOGS/teleop.log" 2>&1 || fail "$1: arming refused"
    p0="$("$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$2")"
    AIROXR_ZENOH_LOCATOR="$2" "$TELEOP" drive 0.3 0 2 >> "$LOGS/teleop.log" 2>&1 || fail "$1: drive failed"
    sleep 1
    p1="$("$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$2")"
    AIROXR_ZENOH_LOCATOR="$2" "$TELEOP" disarm >> "$LOGS/teleop.log" 2>&1 || true
    d="$("$PY" -c 'import math,sys
a=list(map(float,sys.argv[1].split())); b=list(map(float,sys.argv[2].split()))
print("%.3f" % math.hypot(b[0]-a[0], b[1]-a[1]))' "$p0" "$p1")"
    "$PY" -c 'import sys; sys.exit(0 if float(sys.argv[1]) > 0.2 else 1)' "$d" || fail "$1 moved only $d m"
    say "  $1 drove $d m"
}
installs_seen() {  # how many install attempts the S3 has logged, all boots
    cat "$LOGS"/board/board-*.log 2>/dev/null | grep -ac "update/install" || true
}

# --- builds ------------------------------------------------------------------
say "building update_agent, update_cli and teleop_cli in $BUILD"
{ cmake "$BUILD" && cmake --build "$BUILD" --target update_agent update_cli teleop_cli; } \
    > "$LOGS/build.log" 2>&1 || { cat "$LOGS/build.log"; exit 1; }
say "building the Linux rover's images"
"$AIROXR_REPO/scripts/build-linux-image.sh" 1.0.0 "$LOGS/img/linux-1.0.0"
"$AIROXR_REPO/scripts/build-linux-image.sh" 2.0.0 "$LOGS/img/linux-2.0.0"
"$AIROXR_REPO/scripts/build-linux-image.sh" 3.0.0 "$LOGS/img/linux-3.0.0" --selftest-fail
"$AIROXR_REPO/scripts/build-linux-image.sh" 4.0.0 "$LOGS/img/linux-4.0.0"
if [ ! -f "$IMG/s3-4.0.0.bin" ]; then
    say "building the S3 rover's images (s3_rover_update.sh --keep)"
    AIROXR_TEST_PORT="$BASE_PORT" "$AIROXR_REPO/tests/integration/s3_rover_update.sh" --keep "$IMG" "$BUILD" \
        > "$LOGS/s3-build.log" 2>&1 || { tail -30 "$LOGS/s3-build.log"; fail "the S3 images did not build"; }
fi
OP_KEY="$(tail -1 "$IMG/operator.pub" | tr -d '[:space:]')"

# --- releases (a TUF repository; its keys are made here, for this run) ---------
"${FLEET[@]}" release init --keys "$LOGS/keys" --repo "$LOGS/repo" | sed 's/^/  /'
"${FLEET[@]}" release add --keys "$LOGS/keys" --repo "$LOGS/repo" --version 2.0.0 \
    --image linux="$LOGS/img/linux-2.0.0" --image nano="$IMG/s3-2.0.0.bin" | sed 's/^/  /'
"${FLEET[@]}" release add --keys "$LOGS/keys" --repo "$LOGS/repo" --version 3.0.0 \
    --image linux="$LOGS/img/linux-3.0.0" --image nano="$IMG/s3-3.0.0.bin" | sed 's/^/  /'
"${FLEET[@]}" release add --keys "$LOGS/keys" --repo "$LOGS/repo" --version 4.0.0 \
    --image linux="$LOGS/img/linux-4.0.0" --image nano="$IMG/s3-4.0.0.bin" | sed 's/^/  /'
cat > "$LOGS/fleet.toml" <<EOF
[server]
router = "$F_LOC"

[rollout]
soak_s = 15
confirm_s = 300
approval_s = 30

[[robot]]
name = "rover-linux"
kind = "linux"
locator = "$L_LOC"
stage = 1

[[robot]]
name = "rover-s3"
kind = "nano"
locator = "$S_LOC"
stage = 2
EOF

# --- the routers, the rovers, the confirmer -----------------------------------
for loc in "$L_LOC" "$S_LOC" "$F_LOC"; do
    "$ZENOHD" --listen "$loc" --no-multicast-scouting --cfg 'scouting/gossip/enabled:false' \
        > "$LOGS/zenohd-${loc##*:}.log" 2>&1 &
    pids+=($!)
done
for port in "$L_PORT" "$S_PORT" "$F_PORT"; do airoxr_wait_port "$port" || fail "zenohd :$port did not start"; done
for loc in "$L_LOC" "$S_LOC"; do
    "$PY" "$AIROXR_REPO/sim/airoxr_sim.py" --connect "$loc" > "$LOGS/sim-${loc##*:}.log" 2>&1 &
    pids+=($!)
    "$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$loc" > /dev/null || fail "no pose from the simulator on $loc"
done
"$PY" "$AIROXR_REPO/tests/integration/bus_time.py" --connect "$S_LOC" > "$LOGS/bus_time.log" 2>&1 &
pids+=($!)

say "1. both rovers start on 1.0.0"
touch "$LOGS/agent.log"
AIROXR_ZENOH_LOCATOR="$L_LOC" AIROXR_OPERATOR_KEY="$OP_KEY" "$AGENT" --state "$LOGS/agent-state" \
    --install "$LOGS/img/linux-1.0.0" --test-timeout 30 >> "$LOGS/agent.log" 2>&1 &
AGENT_PID=$!
mkdir -p "$LOGS/board"
cp "$IMG/s3-flash-1.0.0.bin" "$LOGS/s3-flash.bin"
airoxr_s3_rover_board "$LOGS/s3-flash.bin" "$LOGS/board" "$S_LOC" &
BOARD_PID=$!
for _ in $(seq 300); do grep -aq "base_controller: ready on .* version 1.0.0" "$LOGS/agent.log" && break; sleep 0.1; done
grep -aq "base_controller: ready on .* version 1.0.0" "$LOGS/agent.log" || fail "rover-linux did not start"
s3_console "base_controller: ready on .* version 1.0.0" 1 180 || fail "rover-s3 did not start"
expect_version rover-linux "$L_LOC" 1.0.0
expect_version rover-s3 "$S_LOC" 1.0.0
start_confirmer yes

say "2. release 2.0.0: canary, soak, then the S3"
rollout 2 2.0.0 || fail "the 2.0.0 rollout did not finish"
grep -q "rover-linux (stage 1): updated 1.0.0->2.0.0" "$LOGS/rollout-2.log" || fail "the canary was not updated"
grep -q "rover-s3 (stage 2): updated 1.0.0->2.0.0" "$LOGS/rollout-2.log" || fail "the S3 was not updated"
expect_version rover-linux "$L_LOC" 2.0.0
expect_version rover-s3 "$S_LOC" 2.0.0
s3_console "base_controller: self-test passed, image confirmed" 1 5 || fail "the S3 did not confirm itself"
drives rover-linux "$L_LOC"
drives rover-s3 "$S_LOC"

say "3. release 3.0.0 fails on the canary: halted before the S3"
before="$(installs_seen)"
rc=0; rollout 3 3.0.0 || rc=$?
[ "$rc" = 3 ] || fail "the 3.0.0 rollout did not halt (exit $rc)"
grep -q "rover-linux (stage 1): halted .*rolled-back" "$LOGS/rollout-3.log" || fail "the canary did not roll back"
grep -q "rover-s3 (stage 2): not-reached" "$LOGS/rollout-3.log" || fail "the S3 was reached"
grep -aq "was not confirmed (exited)" "$LOGS/agent.log" || fail "the agent did not revert 3.0.0"
[ "$(installs_seen)" = "$before" ] || fail "the S3 was asked to install"
expect_version rover-linux "$L_LOC" 2.0.0
expect_version rover-s3 "$S_LOC" 2.0.0

say "4. release 4.0.0 fails on the S3: MCUboot reverts it; the canary keeps 4.0.0"
rc=0; rollout 4 4.0.0 || rc=$?
[ "$rc" = 3 ] || fail "the 4.0.0 rollout did not halt (exit $rc)"
grep -q "rover-linux (stage 1): updated 2.0.0->4.0.0" "$LOGS/rollout-4.log" || fail "the canary did not take 4.0.0"
grep -q "rover-s3 (stage 2): halted .*rolled-back" "$LOGS/rollout-4.log" || fail "the S3 did not roll back"
s3_console "base_controller: version 4.0.0, not confirmed (test boot)" 1 5 ||
    fail "the S3 did not test-boot 4.0.0"
s3_console "base_controller: self-test failed" 1 5 || fail "the S3's self-test did not fail"
expect_version rover-linux "$L_LOC" 4.0.0
expect_version rover-s3 "$S_LOC" 2.0.0

say "5. refused releases: nothing is installed"
before="$(installs_seen)"
agent_lines="$(grep -ac "update/install" "$LOGS/agent.log" || true)"
cp -r "$LOGS/repo" "$LOGS/tampered"
printf '\x01' | dd of="$LOGS/tampered/targets/linux/4.0.0" bs=1 seek=4096 conv=notrunc 2>/dev/null
rc=0; rollout 5a 4.0.0 --repo "$LOGS/tampered" || rc=$?
[ "$rc" = 4 ] && grep -q "does not match" "$LOGS/rollout-5a.log" || fail "a tampered image was not refused"
"${FLEET[@]}" release add --keys "$LOGS/keys" --repo "$LOGS/repo" --version 5.0.0 \
    --image linux="$LOGS/img/linux-2.0.0" --image nano="$IMG/s3-2.0.0.bin" --timestamp-expired > /dev/null
rc=0; rollout 5b 5.0.0 || rc=$?
[ "$rc" = 4 ] && grep -q "expired" "$LOGS/rollout-5b.log" || fail "an expired timestamp was not refused"
"${FLEET[@]}" release init --keys "$LOGS/other-keys" --repo "$LOGS/other-repo" > /dev/null
"${FLEET[@]}" release add --keys "$LOGS/other-keys" --repo "$LOGS/other-repo" --version 2.0.0 \
    --image linux="$LOGS/img/linux-2.0.0" --image nano="$IMG/s3-2.0.0.bin" > /dev/null
rc=0; rollout 5c 2.0.0 --repo "$LOGS/other-repo" || rc=$?
[ "$rc" = 4 ] && grep -q "refused" "$LOGS/rollout-5c.log" || fail "unknown keys were not refused"
[ "$(installs_seen)" = "$before" ] || fail "the S3 saw an install"
[ "$(grep -ac "update/install" "$LOGS/agent.log" || true)" = "$agent_lines" ] || fail "rover-linux saw an install"

say "6. no operator approval: nothing is installed, and robots refuse unsigned installs"
"${FLEET[@]}" release add --keys "$LOGS/keys" --repo "$LOGS/repo" --version 6.0.0 \
    --image linux="$LOGS/img/linux-2.0.0" --image nano="$IMG/s3-2.0.0.bin" > /dev/null
start_confirmer no
rc=0; rollout 6 6.0.0 || rc=$?
[ "$rc" = 3 ] && grep -q "approval: declined" "$LOGS/rollout-6.log" || fail "the rollout went on without approval"
[ "$(installs_seen)" = "$before" ] || fail "the S3 saw an install"
for pair in "rover-linux $L_LOC" "rover-s3 $S_LOC"; do
    set -- $pair
    rc=0; AIROXR_ZENOH_LOCATOR="$2" "$CLI" install "$LOGS/img/linux-2.0.0" > "$LOGS/unsigned-$1.log" 2>&1 || rc=$?
    [ "$rc" = 3 ] && grep -q "refused: needs-token" "$LOGS/unsigned-$1.log" ||
        fail "$1 did not refuse an unsigned install (exit $rc)"
    say "  $1 refused an unsigned install (needs-token)"
done
expect_version rover-linux "$L_LOC" 4.0.0
expect_version rover-s3 "$S_LOC" 2.0.0

say "7. the fleet log"
"${FLEET[@]}" log verify "$LOGS/fleet.jsonl" | sed 's/^/  /' || fail "the fleet log does not verify"
grep -c . "$LOGS/fleet.jsonl" | sed 's/^/  entries: /'
cp "$LOGS/fleet.jsonl" "$LOGS/fleet-tampered.jsonl"
sed -i '5s/"rover-linux"/"rover-linuX"/' "$LOGS/fleet-tampered.jsonl"
if "${FLEET[@]}" log verify "$LOGS/fleet-tampered.jsonl" > "$LOGS/verify-tampered.log"; then
    fail "a changed byte was not reported"
fi
sed 's/^/  /' "$LOGS/verify-tampered.log"

say "PASSED (7 of 7)"
