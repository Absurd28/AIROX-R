#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 4 check (part): the Linux rover's update path, apps/update_agent.
#
# zenohd, the MuJoCo simulator, update_agent running base_controller images
# built by scripts/build-linux-image.sh, and apps/update_cli. Passes when:
#   1. the agent installs 1.0.0, starts it, and reports it confirmed
#   2. an install without a token is refused (needs-token) and logged
#   3. 2.0.0 with a token for exactly that image installs, passes its
#      self-test, and becomes the active image (reported, and its
#      base_controller is ready again)
#   4. 3.0.0, whose self-test fails, installs and gets its test start; it is
#      not confirmed, and 2.0.0 runs again
#   5. the agent stopped during a test start reverts that image when it
#      starts again
#
#   tests/integration/agent_update.sh [host-build-dir]
#
# Needs: a host build with the Zenoh transport (default build/edge-host),
# python with requirements-sim.txt and requirements-dev.txt (AIROXR_PYTHON),
# and scripts/get-zenohd.sh.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
BUILD="${1:-$AIROXR_REPO/build/edge-host}"
PY="${AIROXR_PYTHON:-python3}"
ZENOHD="${AIROXR_ZENOHD:-$HOME/.cache/airoxr-zenohd/zenohd}"
PORT="${AIROXR_TEST_PORT:-7447}"
LOCATOR="tcp/127.0.0.1:$PORT"
LOGS="$(mktemp -d)"
STATE="$LOGS/state"
export AIROXR_ZENOH_LOCATOR="$LOCATOR"
CLI="$BUILD/apps/update_cli/update_cli"
AGENT="$BUILD/apps/update_agent/update_agent"

pids=()
AGENT_PID=""
cleanup() {
    [ -n "$AGENT_PID" ] && kill "$AGENT_PID" 2>/dev/null || true
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
}
trap cleanup EXIT

say() { echo "agent_update: $*"; }
fail() {
    say "FAILED: $*"
    for f in "$LOGS"/agent.log "$LOGS"/sim.log; do
        [ -f "$f" ] && { echo "--- $f"; tail -50 "$f"; }
    done
    say "logs in $LOGS"
    exit 1
}
# wait_for TEXT SECONDS: TEXT appears in the agent's log (after the mark).
MARK=0
mark() { MARK="$(wc -l < "$LOGS/agent.log")"; }
seen() { tail -n +"$((MARK + 1))" "$LOGS/agent.log" | grep -aq -- "$1"; }
wait_for() {
    for _ in $(seq "$((${2} * 10))"); do
        seen "$1" && return 0
        sleep 0.1
    done
    return 1
}
expect_status() {
    "$CLI" status 3 > "$LOGS/status.log" 2>&1 || fail "no /update/status from the agent"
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
start_agent() {
    AIROXR_OPERATOR_KEY="$OPERATOR_KEY" "$AGENT" --state "$STATE" --test-timeout 30 "$@" \
        >> "$LOGS/agent.log" 2>&1 &
    AGENT_PID=$!
}

say "building update_agent and update_cli in $BUILD"
{ cmake "$BUILD" && cmake --build "$BUILD" --target update_agent update_cli; } \
    > "$LOGS/build.log" 2>&1 || { cat "$LOGS/build.log"; exit 1; }
say "building the images"
"$AIROXR_REPO/scripts/build-linux-image.sh" 1.0.0 "$LOGS/img/1.0.0"
"$AIROXR_REPO/scripts/build-linux-image.sh" 2.0.0 "$LOGS/img/2.0.0"
"$AIROXR_REPO/scripts/build-linux-image.sh" 3.0.0 "$LOGS/img/3.0.0" --selftest-fail

"$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen --out "$LOGS/operator.key" > "$LOGS/operator.pub"
OPERATOR_KEY="$(tail -1 "$LOGS/operator.pub" | tr -d '[:space:]')"

"$ZENOHD" --listen "$LOCATOR" --no-multicast-scouting --cfg 'scouting/gossip/enabled:false' \
    > "$LOGS/zenohd.log" 2>&1 &
pids+=($!)
airoxr_wait_port "$PORT" || fail "zenohd did not start"
"$PY" "$AIROXR_REPO/sim/airoxr_sim.py" --connect "$LOCATOR" > "$LOGS/sim.log" 2>&1 &
pids+=($!)
"$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$LOCATOR" > /dev/null || fail "no pose from the simulator"

say "1. the agent installs and runs 1.0.0"
touch "$LOGS/agent.log"
start_agent --install "$LOGS/img/1.0.0"
wait_for "update_agent: ready on" 30 || fail "the agent did not start"
wait_for "base_controller: ready on .* version 1.0.0" 30 || fail "1.0.0 did not start"
expect_status 1.0.0

say "2. no token: refused"
mark
rc=0; install "$LOGS/img/2.0.0" || rc=$?
[ "$rc" = 3 ] || fail "an install without a token was not refused (exit $rc)"
grep -q "needs-token" "$LOGS/install.log" || fail "not refused for needs-token"
wait_for "log: confirm update/install .* needs-token" 5 || fail "the refusal is not logged"
expect_status 1.0.0

say "3. 2.0.0 with its token: installed, self-tested, active"
mark
install "$LOGS/img/2.0.0" "$(token_for "$LOGS/img/2.0.0")" || fail "2.0.0 was not installed"
wait_for "base_controller: self-test passed, image confirmed" 60 || fail "2.0.0 did not confirm itself"
wait_for "update_agent: version 2.0.0 passed its self-test" 10 || fail "the agent did not switch to 2.0.0"
wait_for "log: allow update/confirmed 2.0.0" 5 || fail "the switch is not logged"
expect_status 2.0.0

say "4. 3.0.0 fails its self-test: reverted to 2.0.0"
mark
install "$LOGS/img/3.0.0" "$(token_for "$LOGS/img/3.0.0")" || fail "3.0.0 was not sent"
wait_for "base_controller: self-test failed" 60 || fail "3.0.0 did not fail its self-test"
wait_for "was not confirmed (exited)" 10 || fail "the agent did not revert 3.0.0"
wait_for "log: deny health/update 3.0.0 reverted:exited" 5 || fail "the revert is not logged"
wait_for "base_controller: ready on .* version 2.0.0" 30 || fail "2.0.0 did not start again"
expect_status 2.0.0

say "5. stopped during a test start: reverted at the next start"
# A hand-made interrupted test: slot b says testing (the agent died mid-test).
kill "$AGENT_PID"; wait "$AGENT_PID" 2>/dev/null || true; AGENT_PID=""
active="$(sed -n 's/^active=//p' "$STATE/boot")"
other=a; [ "$active" = a ] && other=b
cp "$LOGS/img/3.0.0" "$STATE/slot-$other/base_controller"
printf 'active=%s\npending=-\ntesting=%s\n' "$active" "$other" > "$STATE/boot"
mark
start_agent
wait_for "was not confirmed (interrupted)" 30 || fail "the interrupted test was not reverted"
wait_for "base_controller: ready on .* version 2.0.0" 30 || fail "2.0.0 did not start after the revert"
expect_status 2.0.0
grep -q "testing=-" "$STATE/boot" || fail "the boot state still says testing"

say "PASSED (5 of 5)"
