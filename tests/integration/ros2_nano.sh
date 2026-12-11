#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 2b ROS 2 check: stock ROS 2 Lyrical tools (rmw_zenoh_cpp) see Nano
# Lite's node and drive its LED, with no bridge.
#
#   ros2 node list                        shows /nano_lite
#   ros2 topic echo --once /diagnostics   prints nano_lite's health
#   ros2 topic pub --once /nano/led       after arming, turns the LED on
#
# The node is apps/nano_node from the nano-coop-host build: no threads and
# single-threaded zenoh-pico, the configuration the ESP8266 runs. The LED's
# state is checked by its read-back in /diagnostics (tests/integration/nano_diag.py).
#
#   tests/integration/ros2_nano.sh [host-build-dir]   (default: build/nano-coop-host)
#
# Needs Docker (ros:lyrical-ros-base) and python with requirements-sim.txt and
# requirements-dev.txt (AIROXR_PYTHON). The ROS 2 router, rmw_zenohd, runs in
# the container on the host network, port 7447.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
BUILD="${1:-$AIROXR_REPO/build/nano-coop-host}"
IMAGE="${AIROXR_ROS2_IMAGE:-ros:lyrical-ros-base}"
PY="${AIROXR_PYTHON:-python3}"
PORT=7447
LOCATOR="tcp/127.0.0.1:$PORT"
NAME="airoxr-ros2-nano-$$"
LOGS="$(mktemp -d)"
export AIROXR_ZENOH_LOCATOR="$LOCATOR"

pids=()
cleanup() {
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    docker rm -f "$NAME" > /dev/null 2>&1 || true
    wait 2>/dev/null || true
}
trap cleanup EXIT
say() { echo "ros2_nano: $*"; }
fail() {
    say "FAILED: $*"
    [ -f "$LOGS/nano.log" ] && { echo "--- nano.log"; tail -40 "$LOGS/nano.log"; }
    docker exec "$NAME" tail -20 /tmp/rmw_zenohd.log 2>/dev/null || true
    exit 1
}
ros2() {
    docker exec "$NAME" bash -c "source /opt/ros/lyrical/setup.bash && export RMW_IMPLEMENTATION=rmw_zenoh_cpp && $*"
}
diag() { "$PY" "$AIROXR_REPO/tests/integration/nano_diag.py" --connect "$LOCATOR" --quiet "$@"; }

say "building nano_node and teleop_cli in $BUILD"
{ cmake "$BUILD" && cmake --build "$BUILD" --target nano_node teleop_cli; } \
    > "$LOGS/build.log" 2>&1 || { cat "$LOGS/build.log"; exit 1; }
"$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen --out "$LOGS/operator.key" > "$LOGS/operator.pub"

say "starting $IMAGE with rmw_zenohd"
docker run -d --name "$NAME" --network host "$IMAGE" sleep infinity > /dev/null
docker exec "$NAME" bash -c "apt-get update -qq && apt-get install -y -qq ros-lyrical-rmw-zenoh-cpp" \
    > "$LOGS/apt.log" 2>&1 || { tail -30 "$LOGS/apt.log"; exit 1; }
docker exec -d "$NAME" bash -c "source /opt/ros/lyrical/setup.bash && \
    ros2 run rmw_zenoh_cpp rmw_zenohd > /tmp/rmw_zenohd.log 2>&1"
airoxr_wait_port "$PORT" || fail "rmw_zenohd did not start"

say "starting nano_node (nano-coop build)"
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

say "ros2 node list"
nodes_out="$(ros2 "ros2 node list --no-daemon" 2>&1 || true)"
echo "$nodes_out"
grep -qx "/nano_lite" <<< "$nodes_out" || fail "/nano_lite not in ros2 node list"

say "ros2 topic echo --once /diagnostics"
echo_out="$(ros2 "timeout 30 ros2 topic echo --once /diagnostics diagnostic_msgs/msg/DiagnosticArray" 2>&1 || true)"
echo "$echo_out" | head -50
grep -q "nano_lite: health" <<< "$echo_out" || fail "no nano_lite status in /diagnostics"
grep -q "hardware_id: host" <<< "$echo_out" || fail "no hardware_id in /diagnostics"

say "disarmed: ros2 topic pub --once /nano/led is refused"
ros2 "timeout 30 ros2 topic pub --once -w 1 /nano/led std_msgs/msg/Bool '{data: true}'" > "$LOGS/pub.log" 2>&1 || {
    cat "$LOGS/pub.log"; fail "ros2 topic pub"; }
sleep 0.5
grep -aq "log: deny nano/led-on led not-armed" "$LOGS/nano.log" || fail "no refusal in the log"
diag --timeout 2.5 --expect led=off --expect armed=no || fail "the LED is not off"

say "arming with a signed token (teleop_cli)"
token="$("$PY" "$AIROXR_REPO/scripts/airoxr-token.py" sign --key "$LOGS/operator.key" --key-id 1 \
    --action nano/arm --target nano --ttl 60)"
"$BUILD/apps/teleop_cli/teleop_cli" nano-arm "$token" > "$LOGS/teleop.log" 2>&1 || fail "teleop nano-arm"
sleep 0.5
grep -aq "log: allow nano/arm nano" "$LOGS/nano.log" || fail "arming was not allowed"

say "armed: ros2 topic pub --once /nano/led turns the LED on"
ros2 "timeout 30 ros2 topic pub --once -w 1 /nano/led std_msgs/msg/Bool '{data: true}'" > "$LOGS/pub.log" 2>&1 || {
    cat "$LOGS/pub.log"; fail "ros2 topic pub"; }
sleep 0.5
grep -aq "log: allow nano/led-on led" "$LOGS/nano.log" || fail "the LED command was not allowed"
diag --timeout 2.5 --expect led=on --expect armed=yes || fail "the LED does not read back on"

say "PASS (ROS 2 lists /nano_lite, echoes its /diagnostics and turns its LED on)"
