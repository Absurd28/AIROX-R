#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 2a check: drive the simulated rover through Core.
#
# zenohd, the MuJoCo simulator (sim/airoxr_sim.py), apps/base_controller and
# apps/teleop_cli. Distances come from MuJoCo's ground-truth pose, not from
# the controller. Passes when:
#   1. disarmed, a /cmd_vel is refused, logged, and the rover does not move
#   2. arming with a signed token is allowed and logged
#   3. a 5 m/s command is refused (outside-envelope) and the rover does not move
#   4. 2 s at 0.3 m/s moves the rover 0.4-0.8 m with less than 10 degrees of yaw,
#      and the base's /odom agrees with MuJoCo to within 0.1 m
#   5. when commands stop, the wheels stop within 0.5 s (deadman)
#   6. angular.z turns it
#   7. a starved control loop trips the watchdog: the wheels stop, the base
#      disarms, and a later command is refused
#
#   tests/integration/sim_drive.sh [--zephyr | --esp32s3 | --edge] [host-build-dir]
#
# --zephyr runs base_controller's Zephyr build (mps2/an385 in QEMU) instead
# of the Linux build. --esp32s3 runs it on the ESP32-S3 in Espressif's QEMU,
# linked to the router over UART1 (scripts/get-zenohd.sh --serial), with its
# wall clock from tests/integration/bus_time.py instead of SNTP. --edge runs
# the Edge image (edge/image) in QEMU's arm64 virt machine: base_controller is
# its systemd service and the router is the guest's own zenohd, which the
# simulator and teleop_cli reach through a forwarded port; the operator key is
# the one the test image was built with (tests/integration/edge_vm.sh --build).
# With AIROXR_EDGE_UP=1 the guest is already running and is left running.
# Needs: a host build with the Zenoh transport (default
# build/edge-host), python with requirements-sim.txt and requirements-dev.txt
# (AIROXR_PYTHON, default python3), scripts/get-zenohd.sh, and for --zephyr
# scripts/zephyr-setup.sh.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
TARGET=linux
if [ "${1:-}" = "--zephyr" ]; then
    TARGET=zephyr
    shift
elif [ "${1:-}" = "--esp32s3" ]; then
    TARGET=zephyr
    airoxr_use_esp32s3
    shift
elif [ "${1:-}" = "--edge" ]; then
    TARGET=edge
    AIROXR_TARGET=edge
    shift
fi
BUILD="${1:-$AIROXR_REPO/build/edge-host}"
PY="${AIROXR_PYTHON:-python3}"
ZENOHD="${AIROXR_ZENOHD:-$HOME/.cache/airoxr-zenohd/zenohd}"
PORT="${AIROXR_TEST_PORT:-7447}"
LOCATOR="tcp/127.0.0.1:$PORT"
GUEST_LOCATOR="tcp/$AIROXR_GUEST_HOST:$PORT"
SERIAL_LISTEN=()
if [ "$AIROXR_TARGET" = esp32s3 ]; then
    ZENOHD="$AIROXR_ZENOHD_SERIAL"
    GUEST_LOCATOR="$AIROXR_S3_LOCATOR"
fi
if [ "$TARGET" = edge ]; then
    PORT="$AIROXR_EDGE_ZENOH_PORT"
    LOCATOR="tcp/127.0.0.1:$PORT"
fi
LOGS="$(mktemp -d)"
export AIROXR_ZENOH_LOCATOR="$LOCATOR"

pids=()
cleanup() {
    [ "$TARGET" = zephyr ] && airoxr_stop_base
    [ "$TARGET" = edge ] && [ "${AIROXR_EDGE_UP:-0}" != 1 ] && airoxr_edge_stop
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
}
trap cleanup EXIT

say() { echo "sim_drive: $*"; }
fail() {
    say "FAILED: $*"
    [ "$TARGET" = edge ] && [ -n "${EDGE_INV:-}" ] && edge_log
    for f in "$LOGS"/base.log "$LOGS"/sim.log; do
        [ -f "$f" ] && { echo "--- $f"; tail -40 "$f"; }
    done
    exit 1
}

pose() { "$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$LOCATOR"; }
odom() { "$PY" "$AIROXR_REPO/tests/integration/odom_pose.py" --connect "$LOCATOR"; }
# moved "x0 y0 yaw0" "x1 y1 yaw1" -> forward distance along the start heading
moved() { "$PY" -c 'import math,sys
a=list(map(float,sys.argv[1].split())); b=list(map(float,sys.argv[2].split()))
print("%.4f" % ((b[0]-a[0])*math.cos(a[2])+(b[1]-a[1])*math.sin(a[2])))' "$1" "$2"; }
dist() { "$PY" -c 'import math,sys
a=list(map(float,sys.argv[1].split())); b=list(map(float,sys.argv[2].split()))
print("%.4f" % math.hypot(b[0]-a[0], b[1]-a[1]))' "$1" "$2"; }
dyaw() { "$PY" -c 'import math,sys
a=float(sys.argv[1].split()[2]); b=float(sys.argv[2].split()[2])
print("%.4f" % math.degrees(math.atan2(math.sin(b-a), math.cos(b-a))))' "$1" "$2"; }
lt() { "$PY" -c 'import sys; sys.exit(0 if abs(float(sys.argv[1])) < float(sys.argv[2]) else 1)' "$1" "$2"; }
between() { "$PY" -c 'import sys; sys.exit(0 if float(sys.argv[2]) <= float(sys.argv[1]) <= float(sys.argv[3]) else 1)' "$1" "$2" "$3"; }
# --edge: base_controller's output is in the guest's journal; only this run's
# invocation of the service counts.
edge_log() {
    airoxr_edge_ssh "journalctl _SYSTEMD_INVOCATION_ID=$EDGE_INV -o cat --no-pager" \
        > "$LOGS/base.log" 2>/dev/null || true
}
logged() { [ "$TARGET" = edge ] && edge_log; grep -aq "log: $1" "$LOGS/base.log"; }
count() { [ "$TARGET" = edge ] && edge_log; grep -ac "log: $1" "$LOGS/base.log" || true; }
teleop() { "$TELEOP" "$@" >> "$LOGS/teleop.log" 2>&1; }

say "building base_controller and teleop_cli in $BUILD"
{ cmake "$BUILD" && cmake --build "$BUILD" --target base_controller teleop_cli; } \
    > "$LOGS/build.log" 2>&1 || { cat "$LOGS/build.log"; exit 1; }
TELEOP="$BUILD/apps/teleop_cli/teleop_cli"

if [ "$TARGET" = edge ]; then
    say "using the Edge test image's operator key"
    cp "$AIROXR_EDGE_TEST/operator.key" "$LOGS/operator.key"
else
    say "making an operator key"
    "$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen --out "$LOGS/operator.key" > "$LOGS/operator.pub"
fi
OPERATOR_KEY="$(cat "$LOGS/operator.pub" 2>/dev/null || true)"
token() {
    "$PY" "$AIROXR_REPO/scripts/airoxr-token.py" sign --key "$LOGS/operator.key" --key-id 1 \
        --action base/arm --target base --ttl 60
}
if [ "$TARGET" = edge ] && [ "${AIROXR_EDGE_UP:-0}" != 1 ]; then
    say "booting the Edge image in QEMU (arm64)"
    airoxr_edge_boot "$AIROXR_EDGE_IMAGE" "$LOGS" || fail "the Edge guest did not boot"
fi

if [ "$TARGET" = zephyr ]; then
    say "building base_controller for $AIROXR_PING_BOARD"
    airoxr_build_base "$GUEST_LOCATOR" "$OPERATOR_KEY" "$LOGS/base-build.log"
fi
if [ "$AIROXR_TARGET" = esp32s3 ]; then
    say "booting the ESP32-S3 in QEMU, paused"
    airoxr_s3_start "$AIROXR_BASE_BUILD" "$LOGS/base.log" || fail "QEMU did not start"
    SERIAL_LISTEN=(--listen "serial/$AIROXR_S3_PTY#baudrate=$AIROXR_S3_BAUD")
fi

if [ "$TARGET" = edge ]; then
    say "using the Edge guest's zenohd through $LOCATOR"
else
    say "starting zenohd on $LOCATOR ${SERIAL_LISTEN[*]}"
    "$ZENOHD" --listen "$LOCATOR" "${SERIAL_LISTEN[@]}" --no-multicast-scouting \
        --cfg 'scouting/gossip/enabled:false' > "$LOGS/zenohd.log" 2>&1 &
    pids+=($!)
fi
airoxr_wait_port "$PORT" || fail "zenohd did not start"

say "starting the simulator"
"$PY" "$AIROXR_REPO/sim/airoxr_sim.py" --connect "$LOCATOR" > "$LOGS/sim.log" 2>&1 &
pids+=($!)
pose > /dev/null || fail "no pose from the simulator"

say "starting base_controller ($TARGET, $AIROXR_TARGET)"
if [ "$AIROXR_TARGET" = esp32s3 ]; then
    "$PY" "$AIROXR_REPO/tests/integration/bus_time.py" --connect "$LOCATOR" > "$LOGS/bus_time.log" 2>&1 &
    pids+=($!)
    airoxr_s3_wait_router "$LOGS/zenohd.log" || fail "zenohd is not on the S3's UART"
    airoxr_s3_continue
elif [ "$TARGET" = zephyr ]; then
    airoxr_run_base "$LOGS/base.log" "$PY"
elif [ "$TARGET" = edge ]; then
    # The service waits for the simulator's sensors at start; restart it now
    # that they are publishing.
    airoxr_edge_ssh sudo systemctl restart airoxr-base-controller || fail "cannot restart the service"
    EDGE_INV="$(airoxr_edge_ssh systemctl show -p InvocationID --value airoxr-base-controller)"
    [ -n "$EDGE_INV" ] || fail "no invocation id for the service"
else
    AIROXR_OPERATOR_KEY="$OPERATOR_KEY" "$BUILD/apps/base_controller/linux/base_controller" \
        --fault-injection > "$LOGS/base.log" 2>&1 &
    pids+=($!)
fi
for _ in $(seq 600); do
    [ "$TARGET" = edge ] && { edge_log; sleep 0.9; }
    grep -aq "base_controller: ready" "$LOGS/base.log" && break
    grep -aq "base_controller: refused\|cannot" "$LOGS/base.log" && fail "base_controller did not start"
    sleep 0.1
done
grep -aq "base_controller: ready" "$LOGS/base.log" || fail "base_controller is not ready"

say "1. disarmed: a command is refused and the rover stays put"
p0="$(pose)"
teleop drive 0.3 0 1 || fail "teleop drive"
sleep 0.5
p1="$(pose)"
logged "deny base/drive base not-armed" || fail "no refusal in the log"
d="$(dist "$p0" "$p1")"
lt "$d" 0.01 || fail "the rover moved $d m while disarmed"
say "   refused and logged; moved $d m"

say "2. arm with a signed token"
teleop arm "$(token)" || fail "teleop arm"
sleep 0.5
logged "allow base/arm base" || fail "arming was not allowed"

say "3. a 5 m/s command is refused"
teleop drive 5.0 0 1 || fail "teleop drive"
sleep 0.5
p2="$(pose)"
logged "deny base/drive base outside-envelope" || fail "no outside-envelope refusal"
d="$(dist "$p1" "$p2")"
lt "$d" 0.01 || fail "the rover moved $d m on a refused command"
say "   refused and logged; moved $d m"

say "4. 2 s at 0.3 m/s"
p3="$(pose)"
o3="$(odom)" || fail "no /odom from base_controller"
teleop drive 0.3 0 2 || fail "teleop drive"
t_end="$(date +%s.%N)"
sleep 0.7
p4="$(pose)"
o4="$(odom)" || fail "no /odom from base_controller"
fwd="$(moved "$p3" "$p4")"
yaw="$(dyaw "$p3" "$p4")"
ofwd="$(moved "$o3" "$o4")"
say "   moved $fwd m forward, yaw $yaw deg; /odom says $ofwd m"
between "$fwd" 0.4 0.8 || fail "moved $fwd m, expected 0.4-0.8 m"
lt "$yaw" 10 || fail "yawed $yaw degrees"
lt "$("$PY" -c 'import sys; print(float(sys.argv[1]) - float(sys.argv[2]))' "$ofwd" "$fwd")" 0.1 \
    || fail "/odom says $ofwd m, MuJoCo says $fwd m"

say "5. deadman: stopped within 0.5 s of the last command"
sleep 0.8
p5="$(pose)"
d="$(dist "$p4" "$p5")"
lt "$d" 0.005 || fail "still moving ($d m) 0.7 s after the last command"
logged "deny health/deadman base no-command" || fail "no deadman entry in the log"
say "   moved $d m between 0.7 s and 1.5 s after the last command"

say "6. angular.z turns it"
p6="$(pose)"
teleop drive 0 1.0 1.5 || fail "teleop drive"
sleep 0.7
p7="$(pose)"
yaw="$(dyaw "$p6" "$p7")"
d="$(dist "$p6" "$p7")"
say "   turned $yaw deg, moved $d m"
between "$yaw" 30 180 || fail "turned $yaw degrees, expected a left turn"

say "7. a starved control loop trips the watchdog"
teleop drive 0.3 0 3 &
drive_pid=$!
sleep 1.5
teleop fault stall_ms=400 || fail "teleop fault"
wait "$drive_pid" || true
sleep 0.8
p8="$(pose)"
sleep 0.5
p9="$(pose)"
logged "deny health/watchdog base/control missed-deadline" || fail "no watchdog trip in the log"
d="$(dist "$p8" "$p9")"
lt "$d" 0.005 || fail "still moving ($d m) after the watchdog trip"
before="$(count "deny base/drive base not-armed")"
teleop drive 0.3 0 1 || fail "teleop drive"
sleep 0.5
p10="$(pose)"
d="$(dist "$p9" "$p10")"
lt "$d" 0.01 || fail "moved $d m after the trip without re-arming"
[ "$(count "deny base/drive base not-armed")" -gt "$before" ] || fail "no refusal after the trip"
say "   tripped, stopped and disarmed; a later command was refused"

if [ "$AIROXR_TARGET" = esp32s3 ]; then say "passed (zephyr, esp32s3)"
elif [ "$TARGET" = edge ]; then say "passed (edge, arm64 QEMU)"
else say "passed ($TARGET)"; fi
