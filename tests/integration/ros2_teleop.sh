#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 2a ROS 2 check: stock ROS 2 Lyrical tools (rmw_zenoh_cpp) drive the
# simulated rover through the Zephyr base controller, with no bridge.
#
#   ros2 topic pub /cmd_vel geometry_msgs/msg/Twist   -> base_controller (Zephyr, QEMU)
#                                                     -> PWM -> MuJoCo
#   ros2 topic echo --once /imu                       <- base_controller
#   ros2 topic echo --once /odom                      <- base_controller
#
# Passes when 2 s of /cmd_vel at 0.3 m/s from ROS 2 moves MuJoCo's rover
# 0.4-0.8 m forward with less than 10 degrees of yaw, ROS 2 prints an
# /imu message from the Zephyr node that feels gravity, and the /odom that
# ROS 2 receives puts the rover within 0.1 m of where MuJoCo says it went.
#
#   tests/integration/ros2_teleop.sh [--edge] [host-build-dir]   (default: build/edge-host)
#
# Needs Docker (ros:lyrical-ros-base), scripts/zephyr-setup.sh, and python
# with requirements-sim.txt and requirements-dev.txt (AIROXR_PYTHON). The ROS 2
# router, rmw_zenohd, runs in the container on the host network, port 7447.
#
# --edge (Phase 2d): base_controller is the service in the Edge image, booted
# in QEMU (arm64), and the router is the Edge guest's zenohd (forwarded to
# AIROXR_EDGE_ZENOH_PORT). ROS 2 connects to it as a client, with no
# rmw_zenohd. Needs the test image from tests/integration/edge_vm.sh --build;
# AIROXR_EDGE_UP=1 uses a guest that is already running.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
TARGET=zephyr
if [ "${1:-}" = "--edge" ]; then TARGET=edge; shift; fi
BUILD="${1:-$AIROXR_REPO/build/edge-host}"
IMAGE="${AIROXR_ROS2_IMAGE:-ros:lyrical-ros-base}"
PY="${AIROXR_PYTHON:-python3}"
PORT=7447
[ "$TARGET" = edge ] && PORT="$AIROXR_EDGE_ZENOH_PORT"
LOCATOR="tcp/127.0.0.1:$PORT"
NAME="airoxr-ros2-teleop-$$"
LOGS="$(mktemp -d)"
export AIROXR_ZENOH_LOCATOR="$LOCATOR"

pids=()
cleanup() {
    if [ "$TARGET" = edge ]; then
        [ "${AIROXR_EDGE_UP:-0}" = 1 ] || airoxr_edge_stop
    else
        airoxr_stop_base
    fi
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    docker rm -f "$NAME" > /dev/null 2>&1 || true
    wait 2>/dev/null || true
}
trap cleanup EXIT
say() { echo "ros2_teleop: $*"; }
fail() {
    say "FAILED: $*"
    edge_log
    for f in "$LOGS"/base.log "$LOGS"/sim.log; do
        [ -f "$f" ] && { echo "--- $f"; tail -40 "$f"; }
    done
    docker exec "$NAME" tail -20 /tmp/rmw_zenohd.log 2>/dev/null || true
    exit 1
}
ROS2_ENV="export RMW_IMPLEMENTATION=rmw_zenoh_cpp"
if [ "$TARGET" = edge ]; then
    # A client of the robot's router (rmw_zenoh's README: ZENOH_CONFIG_OVERRIDE).
    ROS2_ENV="$ROS2_ENV && export ZENOH_CONFIG_OVERRIDE='mode=\"client\";connect/endpoints=[\"$LOCATOR\"]'"
fi
ros2() {
    docker exec "$NAME" bash -c "source /opt/ros/lyrical/setup.bash && $ROS2_ENV && $*"
}
# The Edge service's output for this run, as base.log.
EDGE_INV=""
edge_log() {
    [ -n "$EDGE_INV" ] || return 0
    airoxr_edge_ssh "journalctl _SYSTEMD_INVOCATION_ID=$EDGE_INV -o cat --no-pager" > "$LOGS/base.log" 2>/dev/null || true
}
pose() { "$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$LOCATOR"; }

say "building teleop_cli in $BUILD"
{ cmake "$BUILD" && cmake --build "$BUILD" --target teleop_cli; } > "$LOGS/build.log" 2>&1 || {
    cat "$LOGS/build.log"; exit 1; }

if [ "$TARGET" = edge ]; then
    # The image trusts the test operator key that edge_vm.sh --build made.
    cp "$AIROXR_EDGE_TEST/operator.key" "$LOGS/operator.key" || fail "no test operator key (edge_vm.sh --build)"
    if [ "${AIROXR_EDGE_UP:-0}" != 1 ]; then
        say "booting the Edge image in QEMU (arm64)"
        airoxr_edge_boot "$AIROXR_EDGE_IMAGE" "$LOGS" || fail "the Edge guest did not boot"
    fi
else
    "$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen --out "$LOGS/operator.key" > "$LOGS/operator.pub"
    say "building base_controller for $AIROXR_PING_BOARD"
    airoxr_build_base "tcp/$AIROXR_GUEST_HOST:$PORT" "$(cat "$LOGS/operator.pub")" "$LOGS/base-build.log"
fi

say "starting $IMAGE"
docker run -d --name "$NAME" --network host "$IMAGE" sleep infinity > /dev/null
docker exec "$NAME" bash -c "apt-get update -qq && apt-get install -y -qq ros-lyrical-rmw-zenoh-cpp" \
    > "$LOGS/apt.log" 2>&1 || { tail -30 "$LOGS/apt.log"; exit 1; }
if [ "$TARGET" = edge ]; then
    say "   no rmw_zenohd: ROS 2 uses the Edge guest's zenohd at $LOCATOR"
else
    docker exec -d "$NAME" bash -c "source /opt/ros/lyrical/setup.bash && \
        ros2 run rmw_zenoh_cpp rmw_zenohd > /tmp/rmw_zenohd.log 2>&1"
    airoxr_wait_port "$PORT" || fail "rmw_zenohd did not start"
fi

say "starting the simulator"
"$PY" "$AIROXR_REPO/sim/airoxr_sim.py" --connect "$LOCATOR" > "$LOGS/sim.log" 2>&1 &
pids+=($!)
pose > /dev/null || fail "no pose from the simulator"

if [ "$TARGET" = edge ]; then
    say "restarting base_controller in the Edge guest"
    airoxr_edge_ssh sudo systemctl restart airoxr-base-controller || fail "cannot restart the service"
    EDGE_INV="$(airoxr_edge_ssh systemctl show -p InvocationID --value airoxr-base-controller)"
    for _ in $(seq 120); do
        edge_log
        grep -aq "base_controller: ready" "$LOGS/base.log" && break
        sleep 1
    done
else
    say "starting base_controller in QEMU"
    airoxr_run_base "$LOGS/base.log" "$PY"
    for _ in $(seq 900); do
        grep -aq "base_controller: ready" "$LOGS/base.log" && break
        grep -aq "base_controller: refused\|cannot" "$LOGS/base.log" && fail "base_controller did not start"
        sleep 0.1
    done
fi
grep -aq "base_controller: ready" "$LOGS/base.log" || fail "base_controller is not ready"

say "ros2 topic echo --once /imu"
imu_out="$(ros2 "timeout 60 ros2 topic echo --once /imu sensor_msgs/msg/Imu" 2>&1 || true)"
echo "$imu_out" | head -40
grep -q "linear_acceleration:" <<< "$imu_out" || fail "no /imu message in ROS 2"
az="$(awk '/linear_acceleration:/{f=1} f && /z:/{print $2; exit}' <<< "$imu_out")"
"$PY" -c 'import sys; sys.exit(0 if 9.0 < float(sys.argv[1]) < 10.6 else 1)' "${az:-0}" \
    || fail "/imu linear_acceleration.z is '$az', expected gravity"

say "arming with a signed token (teleop_cli)"
token="$("$PY" "$AIROXR_REPO/scripts/airoxr-token.py" sign --key "$LOGS/operator.key" --key-id 1 \
    --action base/arm --target base --ttl 60)"
"$BUILD/apps/teleop_cli/teleop_cli" arm "$token" > "$LOGS/teleop.log" 2>&1 || fail "teleop arm"
sleep 0.5
edge_log
grep -aq "log: allow base/arm base" "$LOGS/base.log" || fail "arming was not allowed"

say "ros2 topic pub /cmd_vel: 2 s at 0.3 m/s"
p0="$(pose)"
ros2 "ros2 topic pub --rate 10 --times 20 /cmd_vel geometry_msgs/msg/Twist \
    '{linear: {x: 0.3}, angular: {z: 0.0}}'" > "$LOGS/pub.log" 2>&1 || {
    cat "$LOGS/pub.log"; fail "ros2 topic pub"; }
sleep 0.7
p1="$(pose)"
read -r fwd yaw < <("$PY" -c 'import math,sys
a=list(map(float,sys.argv[1].split())); b=list(map(float,sys.argv[2].split()))
f=(b[0]-a[0])*math.cos(a[2])+(b[1]-a[1])*math.sin(a[2])
y=math.degrees(math.atan2(math.sin(b[2]-a[2]), math.cos(b[2]-a[2])))
print("%.4f %.4f" % (f, y))' "$p0" "$p1")
edge_log
accepted="$(grep -ac "log: allow base/drive base" "$LOGS/base.log" || true)"
say "   moved $fwd m forward, yaw $yaw deg ($accepted commands accepted)"
"$PY" -c 'import sys; f,y=map(float,sys.argv[1:]); sys.exit(0 if 0.4<=f<=0.8 and abs(y)<10 else 1)' \
    "$fwd" "$yaw" || fail "moved $fwd m with yaw $yaw deg, expected 0.4-0.8 m and < 10 deg"

say "ros2 topic echo --once /odom"
odom_out="$(ros2 "timeout 60 ros2 topic echo --once /odom nav_msgs/msg/Odometry" 2>&1 || true)"
echo "$odom_out" | head -30
grep -q "child_frame_id: base_link" <<< "$odom_out" || fail "no /odom message in ROS 2"
ox="$(awk '/position:/{f=1} f && /x:/{print $2; exit}' <<< "$odom_out")"
say "   /odom x = $ox m; MuJoCo says $fwd m"
"$PY" -c 'import sys; o,f=map(float,sys.argv[1:]); sys.exit(0 if abs(o-f)<=0.1 else 1)' \
    "$ox" "$fwd" || fail "/odom x is '$ox' m but the rover moved $fwd m"

if [ "$TARGET" = edge ]; then
    say "PASS (ROS 2 drove the simulated rover through the Edge node in QEMU arm64 and read its IMU and odometry)"
else
    say "PASS (ROS 2 drove the simulated rover through the Zephyr node and read its IMU and odometry)"
fi
