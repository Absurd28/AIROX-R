#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 3 check: apps/navigator drives the simulated rover to named places,
# with no assistant.
#
# zenohd, the MuJoCo simulator, apps/base_controller, apps/navigator, and
# apps/teleop_cli sending goals. Where the rover ends up comes from MuJoCo's
# ground-truth pose, not from odometry. Places are in edge/etc/places.toml.
# Passes when:
#   1. disarmed, a goal is refused, logged, and the rover does not move
#   2. arming with a signed token is allowed
#   3. a goal at 5 m/s is refused (outside-envelope) and the rover does not move
#   4. "go to the charger" arrives within 0.25 m of it, and /odom agrees
#   5. a move of -0.5 m and a turn of 90 degrees arrive
#   6. a goal cancelled on the way stops the rover within 0.5 s
#   7. with the navigator killed mid-goal, the base's deadman stops the rover
#      within 0.5 s
#
#   tests/integration/nav_drive.sh [--edge] [host-build-dir]   (default: build/edge-host)
#
# --edge runs base_controller and the navigator as the services of the Edge
# image in QEMU's arm64 virt machine (see sim_drive.sh --edge).
# Needs: a host build with the Zenoh transport, python with
# requirements-sim.txt and requirements-dev.txt (AIROXR_PYTHON), and
# scripts/get-zenohd.sh.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
TARGET=linux
if [ "${1:-}" = "--edge" ]; then
    TARGET=edge
    shift
fi
BUILD="${1:-$AIROXR_REPO/build/edge-host}"
PY="${AIROXR_PYTHON:-python3}"
ZENOHD="${AIROXR_ZENOHD:-$HOME/.cache/airoxr-zenohd/zenohd}"
PORT="${AIROXR_TEST_PORT:-7447}"
if [ "$TARGET" = edge ]; then
    PORT="$AIROXR_EDGE_ZENOH_PORT"
fi
LOCATOR="tcp/127.0.0.1:$PORT"
LOGS="$(mktemp -d)"
export AIROXR_ZENOH_LOCATOR="$LOCATOR"

pids=()
NAV_PID=""
cleanup() {
    [ "$TARGET" = edge ] && [ "${AIROXR_EDGE_UP:-0}" != 1 ] && airoxr_edge_stop
    for pid in "${pids[@]}" $NAV_PID; do kill "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
}
trap cleanup EXIT

say() { echo "nav_drive: $*"; }
# --edge: the services' output is in the guest's journal; only this run's
# invocation of each counts.
edge_logs() {
    airoxr_edge_ssh "journalctl _SYSTEMD_INVOCATION_ID=$BASE_INV -o cat --no-pager" \
        > "$LOGS/base.log" 2>/dev/null || true
    airoxr_edge_ssh "journalctl _SYSTEMD_INVOCATION_ID=$NAV_INV -o cat --no-pager" \
        > "$LOGS/nav.log" 2>/dev/null || true
}
fail() {
    say "FAILED: $*"
    [ "$TARGET" = edge ] && [ -n "${NAV_INV:-}" ] && edge_logs
    for f in "$LOGS"/nav.log "$LOGS"/base.log "$LOGS"/teleop.log; do
        [ -f "$f" ] && { echo "--- $f"; tail -30 "$f"; }
    done
    exit 1
}

pose() { "$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$LOCATOR"; }
odom() { "$PY" "$AIROXR_REPO/tests/integration/odom_pose.py" --connect "$LOCATOR"; }
place() { "$PY" -c 'import sys, tomllib
p = tomllib.load(open(sys.argv[1], "rb"))["places"][sys.argv[2]]
print(p["x"], p["y"])' "$AIROXR_REPO/edge/etc/places.toml" "$1"; }
# to "x0 y0 [yaw0]" "x1 y1 [yaw1]" -> distance
dist() { "$PY" -c 'import math,sys
a=list(map(float,sys.argv[1].split())); b=list(map(float,sys.argv[2].split()))
print("%.4f" % math.hypot(b[0]-a[0], b[1]-a[1]))' "$1" "$2"; }
moved() { "$PY" -c 'import math,sys
a=list(map(float,sys.argv[1].split())); b=list(map(float,sys.argv[2].split()))
print("%.4f" % ((b[0]-a[0])*math.cos(a[2])+(b[1]-a[1])*math.sin(a[2])))' "$1" "$2"; }
dyaw() { "$PY" -c 'import math,sys
a=float(sys.argv[1].split()[2]); b=float(sys.argv[2].split()[2])
print("%.4f" % math.degrees(math.atan2(math.sin(b-a), math.cos(b-a))))' "$1" "$2"; }
lt() { "$PY" -c 'import sys; sys.exit(0 if abs(float(sys.argv[1])) < float(sys.argv[2]) else 1)' "$1" "$2"; }
between() { "$PY" -c 'import sys; sys.exit(0 if float(sys.argv[2]) <= float(sys.argv[1]) <= float(sys.argv[3]) else 1)' "$1" "$2" "$3"; }
navlogged() { [ "$TARGET" = edge ] && edge_logs; grep -aq "log: $1" "$LOGS/nav.log"; }
baselogged() { [ "$TARGET" = edge ] && edge_logs; grep -aq "log: $1" "$LOGS/base.log"; }
teleop() { "$TELEOP" "$@" >> "$LOGS/teleop.log" 2>&1; }
# goal ARGS... -> runs teleop_cli, prints its result line
goal() { "$TELEOP" "$@" 2>&1 | tee -a "$LOGS/teleop.log" | grep "teleop_cli: $1" || true; }

say "building base_controller, navigator and teleop_cli in $BUILD"
{ cmake "$BUILD" && cmake --build "$BUILD" --target base_controller navigator teleop_cli; } \
    > "$LOGS/build.log" 2>&1 || { cat "$LOGS/build.log"; exit 1; }
TELEOP="$BUILD/apps/teleop_cli/teleop_cli"

if [ "$TARGET" = edge ]; then
    say "using the Edge test image's operator key"
    cp "$AIROXR_EDGE_TEST/operator.key" "$LOGS/operator.key"
    if [ "${AIROXR_EDGE_UP:-0}" != 1 ]; then
        say "booting the Edge image in QEMU (arm64)"
        airoxr_edge_boot "$AIROXR_EDGE_IMAGE" "$LOGS" || fail "the Edge guest did not boot"
    fi
    say "using the Edge guest's zenohd through $LOCATOR"
else
    say "making an operator key"
    "$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen --out "$LOGS/operator.key" > "$LOGS/operator.pub"
    say "starting zenohd on $LOCATOR"
    "$ZENOHD" --listen "$LOCATOR" --no-multicast-scouting --cfg 'scouting/gossip/enabled:false' \
        > "$LOGS/zenohd.log" 2>&1 &
    pids+=($!)
fi
airoxr_wait_port "$PORT" || fail "zenohd did not start"
token() {
    "$PY" "$AIROXR_REPO/scripts/airoxr-token.py" sign --key "$LOGS/operator.key" --key-id 1 \
        --action base/arm --target base --ttl 60
}

say "starting the simulator"
"$PY" "$AIROXR_REPO/sim/airoxr_sim.py" --connect "$LOCATOR" > "$LOGS/sim.log" 2>&1 &
pids+=($!)
pose > /dev/null || fail "no pose from the simulator"

say "starting base_controller and the navigator ($TARGET)"
if [ "$TARGET" = edge ]; then
    # Both wait for inputs at start; restart them now that the simulator runs.
    airoxr_edge_ssh sudo systemctl restart airoxr-base-controller airoxr-navigator \
        || fail "cannot restart the services"
    BASE_INV="$(airoxr_edge_ssh systemctl show -p InvocationID --value airoxr-base-controller)"
    NAV_INV="$(airoxr_edge_ssh systemctl show -p InvocationID --value airoxr-navigator)"
    [ -n "$BASE_INV" ] && [ -n "$NAV_INV" ] || fail "no invocation ids for the services"
else
    AIROXR_OPERATOR_KEY="$(cat "$LOGS/operator.pub")" \
        "$BUILD/apps/base_controller/linux/base_controller" > "$LOGS/base.log" 2>&1 &
    pids+=($!)
    "$BUILD/apps/navigator/navigator" > "$LOGS/nav.log" 2>&1 &
    NAV_PID=$!
fi
for _ in $(seq 600); do
    [ "$TARGET" = edge ] && { edge_logs; sleep 0.9; }
    grep -aq "base_controller: ready" "$LOGS/base.log" && grep -aq "navigator: ready" "$LOGS/nav.log" \
        && break
    sleep 0.1
done
grep -aq "base_controller: ready" "$LOGS/base.log" || fail "base_controller is not ready"
grep -aq "navigator: ready" "$LOGS/nav.log" || fail "the navigator is not ready"
odom > /dev/null || fail "no /odom from base_controller"
sleep 1  # a /base/state or two

read -r cx cy < <(place charger)
read -r wx wy < <(place workbench)

say "1. disarmed: a goal is refused and the rover stays put"
p0="$(pose)"
r="$(goal goto "$cx" "$cy" 0 charger)"
say "   $r"
grep -q "failed, .*refused:not-armed" <<< "$r" || fail "the goal was not refused: $r"
navlogged "deny nav/goal charger not-armed" || fail "no not-armed refusal in the navigator's log"
lt "$(dist "$p0" "$(pose)")" 0.01 || fail "the rover moved on a refused goal"

say "2. arm with a signed token"
teleop arm "$(token)" || fail "teleop arm"
sleep 0.7
baselogged "allow base/arm base" || fail "arming was not allowed"

say "3. a goal at 5 m/s is refused"
r="$(goal move 1.0 5.0)"
say "   $r"
grep -q "refused:outside-envelope" <<< "$r" || fail "a 5 m/s goal was not refused: $r"
lt "$(dist "$p0" "$(pose)")" 0.01 || fail "the rover moved on a refused goal"

say "4. go to the charger ($cx, $cy)"
t0=$SECONDS
r="$(goal goto "$cx" "$cy" 0 charger)"
say "   $r ($((SECONDS - t0)) s)"
grep -q "arrived" <<< "$r" || fail "did not arrive: $r"
sleep 0.5
p4="$(pose)"
o4="$(odom)"
d="$(dist "$p4" "$cx $cy")"
e="$(dist "$p4" "$o4")"
say "   MuJoCo puts it $d m from the charger; /odom differs from MuJoCo by $e m"
lt "$d" 0.25 || fail "ended $d m from the charger"
lt "$e" 0.1 || fail "/odom is $e m off"
navlogged "allow nav/goal charger none" || fail "the goal is not in the navigator's log"

say "5. move -0.5 m, then turn 90 degrees"
r="$(goal move -0.5)"
say "   $r"
grep -q "arrived" <<< "$r" || fail "the move did not arrive: $r"
sleep 0.5
p5="$(pose)"
m="$(moved "$p4" "$p5")"
say "   moved $m m"
between "$m" -0.6 -0.4 || fail "moved $m m, expected about -0.5"
r="$(goal turn 90)"
say "   $r"
grep -q "arrived" <<< "$r" || fail "the turn did not arrive: $r"
sleep 0.5
p6="$(pose)"
y="$(dyaw "$p5" "$p6")"
say "   turned $y deg"
between "$y" 80 100 || fail "turned $y deg, expected about 90"

say "6. a goal cancelled on the way stops the rover"
"$TELEOP" goto "$wx" "$wy" 0 workbench >> "$LOGS/teleop.log" 2>&1 &
gpid=$!
sleep 2.5
teleop cancel || fail "teleop cancel"
wait "$gpid" || true
sleep 0.5
p7="$(pose)"
sleep 0.8
p8="$(pose)"
grep -q "goto .*cancelled" "$LOGS/teleop.log" || fail "the goal was not reported cancelled"
d="$(dist "$p7" "$p8")"
say "   cancelled; moved $d m between 0.5 s and 1.3 s after"
lt "$d" 0.005 || fail "still moving ($d m) after the cancel"
# The workbench is behind it, so in 2.5 s it may only have turned.
lt 0.05 "$(dist "$p6" "$p7")" || lt 10 "$(dyaw "$p6" "$p7")" \
    || fail "the rover never moved toward the workbench"

say "7. the navigator killed mid-goal: the base's deadman stops the rover"
"$TELEOP" goto 0 0 0 start >> "$LOGS/teleop.log" 2>&1 &
gpid=$!
sleep 2.5
if [ "$TARGET" = edge ]; then
    airoxr_edge_ssh sudo systemctl kill --signal=KILL airoxr-navigator || fail "cannot kill the navigator"
else
    kill -9 "$NAV_PID"
    NAV_PID=""
fi
sleep 0.7
p9="$(pose)"
sleep 0.8
p10="$(pose)"
kill "$gpid" 2>/dev/null || true
d="$(dist "$p9" "$p10")"
say "   moved $d m between 0.7 s and 1.5 s after the kill"
lt "$d" 0.005 || fail "still moving ($d m) after the navigator died"
baselogged "deny health/deadman base no-command" || fail "no deadman entry in the base's log"

say "passed ($TARGET)"
