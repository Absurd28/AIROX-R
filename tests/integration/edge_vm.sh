#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 2d check: the AIROX-R Edge image (edge/image) in QEMU's arm64 virt
# machine. Passes when:
#   1. the guest runs the PREEMPT_RT kernel (uname -v, /sys/kernel/realtime)
#   2. with the simulator connected to the guest's router, airoxr-zenohd and
#      airoxr-base-controller are active and base_controller is ready
#   3. base_controller runs as the airoxr user, not root, with SCHED_FIFO
#   4. Core's unit tests, cross-built for arm64, pass in the guest
#   5. the 7 simulated drive checks pass with base_controller in the guest
#      (tests/integration/sim_drive.sh --edge)
#   6. the action log on disk: the drive's entries are there and intact
#      (airoxr-log verify); an arming token signed by the wrong key is
#      refused and logged; the entries survive a service restart and a
#      reboot; a copy with one changed byte is reported as broken
#   7. the navigator, as the guest's service, passes the 7 navigation checks
#      (tests/integration/nav_drive.sh --edge)
#   8. AIRA-R and its model on the host drive the guest's robot side: "drive
#      to the charger" by text, with the operator's arming and read-back, and
#      the navigator finishing with llama-server killed
#      (tests/integration/assistant_drive.sh --edge --real)
#   9. the same by voice: a spoken "drive to the charger" and a spoken "yes"
#      (synthetic user), whisper.cpp and Kokoro on the host, the robot side
#      in the guest (tests/integration/assistant_drive.sh --edge --voice;
#      needs scripts/get-whisper.sh, scripts/get-voice-models.sh and
#      AIROXR_TTS_PYTHON). The network stays on here: the guest is reached
#      through QEMU's port forwards on the host's loopback.
#
#   tests/integration/edge_vm.sh [--build] [arm64-build-dir] [host-build-dir]
#
# --build first makes the test image: test-only operator and SSH keys in
# ~/.cache/airoxr-edge-test (made once, never in the repository), the package
# from the arm64 build, and edge/image/build-qemu.sh with --fault-injection
# for check 7 of the drive. Needs: an edge-arm64 build with its package
# (default ~/.cache/airoxr-edge/build), a host build with teleop_cli (default
# build/edge-host), python with requirements-sim.txt (AIROXR_PYTHON).
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
BUILD_IMAGE=0
if [ "${1:-}" = "--build" ]; then BUILD_IMAGE=1; shift; fi
ARM="${1:-$HOME/.cache/airoxr-edge/build}"
HOST_BUILD="${2:-$AIROXR_REPO/build/edge-host}"
PY="${AIROXR_PYTHON:-python3}"
LOCATOR="tcp/127.0.0.1:$AIROXR_EDGE_ZENOH_PORT"
LOGS="$(mktemp -d)"
T="$AIROXR_EDGE_TEST"

pids=()
cleanup() {
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    airoxr_edge_stop
    wait 2>/dev/null || true
}
trap cleanup EXIT
say() { echo "edge_vm: $*"; }
fail() {
    say "FAILED: $*"
    [ -f "$LOGS/show.log" ] && { echo "--- airoxr-log show (last 15)"; tail -15 "$LOGS/show.log"; }
    [ -f "$LOGS/console.log" ] && { echo "--- console"; tail -30 "$LOGS/console.log"; }
    exit 1
}

if [ "$BUILD_IMAGE" = 1 ]; then
    mkdir -p "$T"
    [ -f "$T/operator.key" ] || "$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen \
        --out "$T/operator.key" > "$T/operator.pub"
    [ -f "$T/id_ed25519" ] || ssh-keygen -q -t ed25519 -N '' -C airoxr-edge-test -f "$T/id_ed25519"
    deb="$(ls "$ARM"/airoxr-edge_*_arm64.deb | tail -1)"
    say "building the test image from $(basename "$deb")"
    bash "$AIROXR_REPO/edge/image/build-qemu.sh" --deb "$deb" --out "$AIROXR_EDGE_IMAGE" \
        --operator-key "$(cat "$T/operator.pub")" --ssh-key "$T/id_ed25519.pub" \
        --base-args --fault-injection
fi
[ -f "$AIROXR_EDGE_IMAGE" ] || fail "no test image at $AIROXR_EDGE_IMAGE (run with --build)"

say "booting $(basename "$AIROXR_EDGE_IMAGE") in QEMU (arm64, software emulation)"
start=$(date +%s)
airoxr_edge_boot "$AIROXR_EDGE_IMAGE" "$LOGS" || fail "the guest did not boot"
say "   SSH after $(( $(date +%s) - start )) s"

say "1. the kernel is PREEMPT_RT"
kv="$(airoxr_edge_ssh 'uname -r; uname -v; cat /sys/kernel/realtime 2>/dev/null || echo none')"
echo "$kv" | sed 's/^/edge_vm:    /'
echo "$kv" | sed -n 2p | grep -q PREEMPT_RT || fail "uname -v does not say PREEMPT_RT"
[ "$(echo "$kv" | sed -n 3p)" = 1 ] || fail "/sys/kernel/realtime is not 1"

say "2. the services are active, with the simulator on the guest's router"
"$PY" "$AIROXR_REPO/sim/airoxr_sim.py" --connect "$LOCATOR" > "$LOGS/sim.log" 2>&1 &
pids+=($!)
"$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$LOCATOR" > /dev/null || fail "no pose from the simulator"
airoxr_edge_ssh sudo systemctl restart airoxr-base-controller || fail "cannot restart the service"
inv="$(airoxr_edge_ssh systemctl show -p InvocationID --value airoxr-base-controller)"
ready=0
for _ in $(seq 120); do
    if airoxr_edge_ssh "journalctl _SYSTEMD_INVOCATION_ID=$inv -o cat --no-pager" | grep -q "base_controller: ready"; then
        ready=1; break
    fi
    sleep 1
done
[ "$ready" = 1 ] || { airoxr_edge_ssh "journalctl -u airoxr-base-controller -n 20 --no-pager"; fail "base_controller is not ready"; }
active="$(airoxr_edge_ssh systemctl is-active airoxr-zenohd airoxr-base-controller | tr '\n' ' ')"
say "   is-active: $active"
[ "$active" = "active active " ] || fail "a service is not active"

say "3. base_controller runs as airoxr with SCHED_FIFO"
ps_line="$(airoxr_edge_ssh 'ps -o user=,cls=,rtprio= -C base_controller' | head -1 | xargs)"
say "   user, class, priority: $ps_line"
[ "$ps_line" = "airoxr FF 50" ] || fail "expected 'airoxr FF 50'"

say "4. Core's unit tests (arm64) in the guest"
tests=(test_result test_action test_variant test_cdr test_msgs test_crypto test_token
       test_action_log test_broker test_pal test_watchdog test_ros2_keys test_node test_hal
       test_hal_linux test_hal_sim test_action_log_file test_base_controller test_nano_node
       test_update_node)
airoxr_edge_ssh 'rm -rf ~/airoxr-tests && mkdir ~/airoxr-tests'
airoxr_edge_put "${tests[@]/#/$ARM/tests/}" "airoxr-tests/" || fail "cannot copy the tests"
passed=0
for t in "${tests[@]}"; do
    if airoxr_edge_ssh "cd ~/airoxr-tests && ./$t" > "$LOGS/$t.log" 2>&1; then
        passed=$((passed + 1))
    else
        say "   $t FAILED"; tail -20 "$LOGS/$t.log"
    fi
done
say "   $passed of ${#tests[@]} passed"
[ "$passed" = "${#tests[@]}" ] || fail "unit tests failed on arm64"

say "5. the simulated drive, base_controller in the guest"
kill "${pids[@]}" 2>/dev/null || true
wait 2>/dev/null || true
pids=()
if ! AIROXR_EDGE_UP=1 AIROXR_PYTHON="$PY" bash "$AIROXR_REPO/tests/integration/sim_drive.sh" \
        --edge "$HOST_BUILD" | sed 's/^/edge_vm:    /'; then
    fail "the simulated drive failed"
fi

say "6. the action log on disk"
LOGF=/var/lib/airoxr/actions.log
# The files, oldest first, and their entry count from airoxr-log verify.
log_verify() { airoxr_edge_ssh "sudo sh -c 'airoxr-log verify \$(ls $LOGF.1 2>/dev/null) $LOGF'"; }
entries() { log_verify | sed -n 's/.*: \([0-9]*\) entries.*/\1/p' | awk '{n += $1} END {print n + 0}'; }
# The entries, saved to $LOGS/show.log. Checks search the saved copy: grep -q
# on a live pipe would stop ssh early, and pipefail would count that as failed.
log_show() { airoxr_edge_ssh "sudo sh -c 'airoxr-log show \$(ls $LOGF.1 2>/dev/null) $LOGF'" > "$LOGS/show.log" 2>/dev/null; }
logged() { grep -q -- "$1" "$LOGS/show.log"; }
log_verify | sed 's/^/edge_vm:    /' || fail "the log after the drive is not intact"
n1="$(entries)"
log_show || fail "cannot read the log on disk"
logged " deny base/drive base not-armed " || fail "the drive's refusal is not in the log on disk"
logged " allow base/arm base " || fail "the drive's arming is not in the log on disk"
say "   after the drive: $n1 entries, intact"

"$PY" "$AIROXR_REPO/sim/airoxr_sim.py" --connect "$LOCATOR" > "$LOGS/sim2.log" 2>&1 &
pids+=($!)
"$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$LOCATOR" > /dev/null || fail "no pose from the simulator"
airoxr_edge_ssh sudo systemctl restart airoxr-base-controller || fail "cannot restart the service"
inv="$(airoxr_edge_ssh systemctl show -p InvocationID --value airoxr-base-controller)"
ready=0
for _ in $(seq 120); do
    if airoxr_edge_ssh "journalctl _SYSTEMD_INVOCATION_ID=$inv -o cat --no-pager" > "$LOGS/base6.log" &&
       grep -q "base_controller: ready" "$LOGS/base6.log"; then
        ready=1; break
    fi
    sleep 1
done
[ "$ready" = 1 ] || { cat "$LOGS/base6.log"; fail "base_controller is not ready after the restart"; }
grep -q "action log $LOGF, $n1 entries" "$LOGS/base6.log" ||
    { grep "action log" "$LOGS/base6.log"; fail "the restarted service did not reload $n1 entries"; }
say "   restarted: the service reloaded $n1 entries"

# A token signed by a key the robot does not trust: a hazardous action with
# no valid token. A test-only key, made here and thrown away.
"$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen --out "$LOGS/wrong.key" > /dev/null
wrong="$("$PY" "$AIROXR_REPO/scripts/airoxr-token.py" sign --key "$LOGS/wrong.key" --key-id 1 \
    --action base/arm --target base --ttl 60)"
AIROXR_ZENOH_LOCATOR="$LOCATOR" "$HOST_BUILD/apps/teleop_cli/teleop_cli" arm "$wrong" \
    > "$LOGS/teleop6.log" 2>&1 || { cat "$LOGS/teleop6.log"; fail "teleop arm with the wrong key"; }
sleep 2
log_show || fail "cannot read the log on disk"
logged " deny base/arm base bad-token" || fail "the refused arming is not in the log on disk"
n2="$(entries)"
[ "$n2" -gt "$n1" ] || fail "no new entries ($n1, then $n2)"
say "   the wrong key's arming: refused and on disk ($n2 entries)"

kill "${pids[@]}" 2>/dev/null || true
wait 2>/dev/null || true
pids=()
say "   rebooting the guest"
airoxr_edge_reboot || fail "the guest did not come back after the reboot"
log_verify > "$LOGS/verify-reboot.log" || { cat "$LOGS/verify-reboot.log"; fail "the log is not intact after the reboot"; }
n3="$(entries)"
[ "$n3" -ge "$n2" ] || fail "entries lost in the reboot ($n2, then $n3)"
log_show || fail "cannot read the log on disk"
logged " deny base/arm base bad-token" || fail "the refused arming is gone after the reboot"
say "   after the reboot: $n3 entries, intact"

# One changed byte in a copy (the service keeps using the real log).
airoxr_edge_ssh "sudo cp $LOGF /tmp/tampered.log && sudo python3 -c 'import sys; p=sys.argv[1]; b=bytearray(open(p,\"rb\").read()); b[len(b)//2]^=1; open(p,\"wb\").write(b)' /tmp/tampered.log" \
    || fail "cannot make the changed copy"
if airoxr_edge_ssh "sudo airoxr-log verify /tmp/tampered.log" > "$LOGS/tampered.log" 2>&1; then
    cat "$LOGS/tampered.log"; fail "a changed byte was not found"
fi
grep -q BROKEN "$LOGS/tampered.log" || { cat "$LOGS/tampered.log"; fail "verify did not say BROKEN"; }
sed 's/^/edge_vm:    /' "$LOGS/tampered.log" | grep BROKEN
airoxr_edge_ssh "sudo rm -f /tmp/tampered.log"

say "7. the navigator in the guest"
kill "${pids[@]}" 2>/dev/null || true
wait 2>/dev/null || true
pids=()
if ! AIROXR_EDGE_UP=1 AIROXR_PYTHON="$PY" bash "$AIROXR_REPO/tests/integration/nav_drive.sh" \
        --edge "$HOST_BUILD" | sed 's/^/edge_vm:    /'; then
    fail "the navigation checks failed"
fi

say "8. AIRA-R on the host, with its model, drives the guest's robot side"
if ! AIROXR_EDGE_UP=1 AIROXR_PYTHON="$PY" bash "$AIROXR_REPO/tests/integration/assistant_drive.sh" \
        --edge --real "$HOST_BUILD" | sed 's/^/edge_vm:    /'; then
    fail "AIRA-R's drive failed"
fi

say "9. the same by voice"
if ! AIROXR_EDGE_UP=1 AIROXR_PYTHON="$PY" bash "$AIROXR_REPO/tests/integration/assistant_drive.sh" \
        --edge --voice "$HOST_BUILD" | sed 's/^/edge_vm:    /'; then
    fail "AIRA-R's drive by voice failed"
fi

say "passed (edge, arm64 QEMU)"
