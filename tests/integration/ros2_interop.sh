#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 1 ROS 2 check: a stock ROS 2 Lyrical node using rmw_zenoh_cpp
# receives /chatter from the Zephyr node (ping_zephyr, a Cortex-M3 in QEMU) with no
# bridge, and ROS 2's graph tools list the topic and the node.
#
#   tests/integration/ros2_interop.sh [--esp32s3]
#
# --esp32s3 runs ping_zephyr on the ESP32-S3 in Espressif's QEMU instead. Its
# only link is UART1, and rmw_zenohd has no serial link, so a second Zenoh
# router (zenohd built by scripts/get-zenohd.sh --serial) listens on the S3's
# pty and connects to rmw_zenohd over TCP. Both are plain Zenoh routers; no
# ROS bridge or message translation is involved.
#
# Needs Docker (image ros:lyrical-ros-base, about 1 GB) and
# scripts/zephyr-setup.sh. The ROS 2 router, rmw_zenohd, runs in the
# container on the host network, port AIROXR_TEST_PORT (default 7447).
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
if [ "${1:-}" = "--esp32s3" ]; then
    airoxr_use_esp32s3
fi
IMAGE="${AIROXR_ROS2_IMAGE:-ros:lyrical-ros-base}"
PORT="${AIROXR_TEST_PORT:-7447}"
GUEST_LOCATOR="tcp/$AIROXR_GUEST_HOST:$PORT"
[ "$AIROXR_TARGET" = esp32s3 ] && GUEST_LOCATOR="$AIROXR_S3_LOCATOR"
SERIAL_ROUTER_PID=""
NAME="airoxr-ros2-$$"
LOGS="$(mktemp -d)"

cleanup() {
    airoxr_stop_ping
    [ -n "$SERIAL_ROUTER_PID" ] && kill "$SERIAL_ROUTER_PID" 2>/dev/null || true
    docker rm -f "$NAME" > /dev/null 2>&1 || true
}
trap cleanup EXIT
say() { echo "ros2_interop: $*"; }
# Each ros2 command gets a hard limit: ros2 topic echo can ignore the SIGTERM
# from timeout (CI once waited an hour for it), so KILL follows after 10 s,
# and docker exec itself is bounded too.
ros2() {
    timeout -k 10 120 docker exec "$NAME" bash -c \
        "source /opt/ros/lyrical/setup.bash && export RMW_IMPLEMENTATION=rmw_zenoh_cpp && timeout -k 10 60 $*"
}

say "building ping_zephyr for $AIROXR_PING_BOARD (router $GUEST_LOCATOR)"
airoxr_build_ping "$GUEST_LOCATOR" "$LOGS/ping-build.log"

say "starting $IMAGE with rmw_zenohd on port $PORT"
docker run -d --name "$NAME" --network host "$IMAGE" sleep infinity > /dev/null
docker exec "$NAME" bash -c "apt-get update -qq && apt-get install -y -qq ros-lyrical-rmw-zenoh-cpp" \
    > "$LOGS/apt.log" 2>&1 || { tail -30 "$LOGS/apt.log"; exit 1; }
# rmw_zenohd listens on 7447 by default; another port goes through rmw_zenoh's
# ZENOH_CONFIG_OVERRIDE.
override=""
if [ "$PORT" != 7447 ]; then
    override="ZENOH_CONFIG_OVERRIDE='listen/endpoints=[\"tcp/127.0.0.1:$PORT\"]'"
fi
docker exec -d "$NAME" bash -c "source /opt/ros/lyrical/setup.bash && $override \
    ros2 run rmw_zenoh_cpp rmw_zenohd > /tmp/rmw_zenohd.log 2>&1"
airoxr_wait_port "$PORT" || { say "rmw_zenohd did not start"; docker exec "$NAME" cat /tmp/rmw_zenohd.log; exit 1; }

say "running ping_zephyr in QEMU"
if [ "$AIROXR_TARGET" = esp32s3 ]; then
    airoxr_s3_start "$AIROXR_PING_BUILD" "$LOGS/ping.log"
    say "serial router on $AIROXR_S3_PTY, connected to rmw_zenohd on tcp/127.0.0.1:$PORT"
    "$AIROXR_ZENOHD_SERIAL" --listen "serial/$AIROXR_S3_PTY#baudrate=$AIROXR_S3_BAUD" \
        --connect "tcp/127.0.0.1:$PORT" --no-multicast-scouting > "$LOGS/zenohd-serial.log" 2>&1 &
    SERIAL_ROUTER_PID=$!
    airoxr_s3_wait_router "$LOGS/zenohd-serial.log" || { tail -20 "$LOGS/zenohd-serial.log"; exit 1; }
    airoxr_s3_continue
else
    airoxr_run_ping "$LOGS/ping.log"
fi

say "ros2 topic echo --once /chatter"
echo_out="$(ros2 "ros2 topic echo --once /chatter std_msgs/msg/String" 2>&1 || true)"
echo "$echo_out"
list_out="$(ros2 "ros2 topic list --no-daemon" 2>&1 || true)"
echo "--- ros2 topic list ---"; echo "$list_out"
nodes_out="$(ros2 "ros2 node list --no-daemon" 2>&1 || true)"
echo "--- ros2 node list ---"; echo "$nodes_out"
echo "--- ping_zephyr ---"; grep -a "ping_zephyr" "$LOGS/ping.log" | head -5 || true

ok=1
grep -q "Hello from AIROX-R on Zephyr" <<< "$echo_out" || { say "FAIL: no /chatter message"; ok=0; }
grep -qx "/chatter" <<< "$list_out" || { say "FAIL: /chatter not in ros2 topic list"; ok=0; }
grep -qx "/ping_zephyr" <<< "$nodes_out" || { say "FAIL: /ping_zephyr not in ros2 node list"; ok=0; }
if [ "$ok" = 1 ]; then
    say "PASS (ROS 2 received /chatter from Zephyr; topic and node are listed)"
    exit 0
fi
docker exec "$NAME" tail -20 /tmp/rmw_zenohd.log || true
exit 1
