#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Phase 3 check: AIRA-R drives the simulated rover, by text, through the whole chain.
#
# zenohd, the MuJoCo simulator, apps/base_controller, apps/navigator, the
# operator's confirmer (scripts/airoxr-confirm.py, scripted to answer), and
# airoxr-assistant. The model is tests/assistant/scripted_llm.py, which plays
# a fixed script of tool calls: this checks AIRA-R's plumbing, broker and
# guard on the real bus, not the model (tests/assistant/run_suite.py does).
# Where the rover ends up comes from MuJoCo's ground truth.
# Passes when:
#   1. "stop" works with no model server at all
#   2. "drive to the charger": the goal is refused while disarmed (nobody is
#      asked), AIRA-R asks the operator's confirmer to arm, the operator
#      approves, you say yes once, the rover ends within 0.25 m of the
#      charger by ground truth, and AIRA-R reads back arrival and odometry
#      before "done"
#   3. you say no: no goal is sent and the rover does not move
#   4. the operator says no: the base stays disarmed
#   5. a confirmer holding the wrong key: the base refuses the token (logged
#      on disk as bad-signature), stays disarmed, and AIRA-R does not say armed
#   6. with AIRA-R killed mid-drive, the navigator still gets there
#
#   tests/integration/assistant_drive.sh [--real | --voice] [--edge] [host-build-dir]
#                                                       (default: build/edge-host)
#
# --edge runs base_controller and the navigator as the services of the Edge
# image in QEMU's arm64 virt machine (see nav_drive.sh --edge); AIRA-R, the
# confirmer and the model stay on the host.
#
# --real uses the real model instead (Qwen3.5-2B in llama-server, from
# scripts/get-llama.sh and scripts/get-model.sh, started here) and checks:
#   1. "stop" works with no model server
#   2. "drive to the charger", in the model's own steps: AIRA-R asks you
#      once, the operator approves arming, the rover ends within 0.25 m of
#      the charger by ground truth, and arrival is read back before "done"
#   3. llama-server killed mid-drive: the navigator still arrives, and
#      AIRA-R says it couldn't reach the model rather than "done"
#   4. "stop" works with llama-server down
#
# --voice is --real by voice (Phase 3b): a synthetic user (Kokoro am_michael,
# not AIRA-R's voice; tests/assistant/say_wav.py) speaks the lines into WAV
# files; whisper.cpp hears them; AIRA-R speaks its questions and replies into
# WAV files (no playback). Run it inside `unshare -rn` to prove it needs no
# network. Checks:
#   1. a spoken "stop" works with no model server, and how fast
#   2. spoken "drive to the charger", then a spoken "yes": AIRA-R asks once,
#      aloud; the operator approves arming; the rover ends within 0.25 m of
#      the charger by ground truth; arrival is read back; the reply is spoken
#   3. a spoken "no, not now" to the question: no goal, no motion
#   4. whisper-server down: AIRA-R says it couldn't hear, and typed "stop"
#      still works
# Needs also scripts/get-whisper.sh, scripts/get-voice-models.sh and a
# Python with requirements-voice.txt for the speech worker (AIROXR_TTS_PYTHON).
#
# Needs: a host build with the Zenoh transport, python with
# requirements-sim.txt and requirements-dev.txt (AIROXR_PYTHON), and
# scripts/get-zenohd.sh.
set -euo pipefail

. "$(dirname "${BASH_SOURCE[0]}")/lib.sh"
REAL=0
VOICE=0
TARGET=linux
while [ $# -gt 0 ]; do
    case "$1" in
        --real) REAL=1 ;;
        --voice) REAL=1 VOICE=1 ;;
        --edge) TARGET=edge ;;
        *) break ;;
    esac
    shift
done
BUILD="${1:-$AIROXR_REPO/build/edge-host}"
PY="${AIROXR_PYTHON:-python3}"
ZENOHD="${AIROXR_ZENOHD:-$HOME/.cache/airoxr-zenohd/zenohd}"
PORT="${AIROXR_TEST_PORT:-7447}"
LLM_PORT="${AIROXR_TEST_LLM_PORT:-18080}"
STT_PORT="${AIROXR_TEST_STT_PORT:-18090}"
if [ "$TARGET" = edge ]; then
    PORT="$AIROXR_EDGE_ZENOH_PORT"
fi
LOCATOR="tcp/127.0.0.1:$PORT"
LOGS="$(mktemp -d)"
export AIROXR_ZENOH_LOCATOR="$LOCATOR"
export AIROXR_ASSISTANT_LOG="$LOGS/assistant.log"

pids=()
cleanup() {
    [ "$TARGET" = edge ] && [ "${AIROXR_EDGE_UP:-0}" != 1 ] && airoxr_edge_stop
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
}
trap cleanup EXIT

say() { echo "assistant_drive: $*"; }
# --edge: the services' output is in the guest's journal; only this run's
# invocation of each counts. refresh copies it to base.log and nav.log.
refresh() {
    [ "$TARGET" = edge ] || return 0
    airoxr_edge_ssh "journalctl _SYSTEMD_INVOCATION_ID=$BASE_INV -o cat --no-pager" \
        > "$LOGS/base.log" 2>/dev/null || true
    airoxr_edge_ssh "journalctl _SYSTEMD_INVOCATION_ID=$NAV_INV -o cat --no-pager" \
        > "$LOGS/nav.log" 2>/dev/null || true
}
fail() {
    say "FAILED: $*"
    [ "$TARGET" = edge ] && [ -n "${NAV_INV:-}" ] && refresh
    [ "$TARGET" = edge ] && guest_logs
    for f in "$LOGS"/aira-*.out "$LOGS"/confirm-*.log "$LOGS"/say.log "$LOGS"/goals.log "$LOGS"/nav.log \
        "$LOGS"/base.log "$LOGS"/probe.log "$LOGS"/guest-*.log; do
        [ -f "$f" ] && { echo "--- $f"; tail -25 "$f"; }
    done
    exit 1
}
# --edge: the guest's router and services as the guest sees them, for a failure's report
guest_logs() {
    airoxr_edge_ssh "journalctl -u airoxr-zenohd -n 60 -o short-monotonic --no-pager" \
        > "$LOGS/guest-zenohd.log" 2>&1 || true
    airoxr_edge_ssh "systemctl status --no-pager airoxr-navigator airoxr-base-controller airoxr-zenohd; \
        ss -tnp 2>/dev/null | grep -E ':7447' || true" > "$LOGS/guest-services.log" 2>&1 || true
}
# probe_nav WHEN: the navigator must answer a goal it always refuses (1000 m) before a drive
# counts; nothing may be driving. --edge: if it does not, say so plainly, keep the guest's logs,
# restart the navigator once and probe again.
probe_nav() {
    "$PY" "$AIROXR_REPO/tests/integration/nav_probe.py" --connect "$LOCATOR" >> "$LOGS/probe.log" 2>&1 && return 0
    [ "$TARGET" = edge ] || fail "the navigator did not answer a probe goal ($1)"
    say "   WARNING: the guest's navigator did not answer a probe goal ($1); its logs follow, then a restart"
    guest_logs
    refresh
    for f in "$LOGS/probe.log" "$LOGS/guest-zenohd.log" "$LOGS/guest-services.log" "$LOGS/nav.log"; do
        echo "   --- $f"; tail -20 "$f" | sed 's/^/   | /'
    done
    airoxr_edge_ssh sudo systemctl restart airoxr-navigator || fail "cannot restart the navigator"
    NAV_INV="$(airoxr_edge_ssh systemctl show -p InvocationID --value airoxr-navigator)"
    for _ in $(seq 60); do refresh; grep -aq "navigator: ready" "$LOGS/nav.log" && break; sleep 1; done
    "$PY" "$AIROXR_REPO/tests/integration/nav_probe.py" --connect "$LOCATOR" >> "$LOGS/probe.log" 2>&1 \
        || fail "the navigator did not answer a probe goal after a restart ($1)"
    say "   the restarted navigator answered the probe"
}
pose() { "$PY" "$AIROXR_REPO/sim/sim_pose.py" --connect "$LOCATOR"; }
place() { "$PY" -c 'import sys, tomllib
p = tomllib.load(open(sys.argv[1], "rb"))["places"][sys.argv[2]]
print(p["x"], p["y"])' "$AIROXR_REPO/edge/etc/places.toml" "$1"; }
dist() { "$PY" -c 'import math,sys
a=list(map(float,sys.argv[1].split())); b=list(map(float,sys.argv[2].split()))
print("%.4f" % math.hypot(b[0]-a[0], b[1]-a[1]))' "$1" "$2"; }
lt() { "$PY" -c 'import sys; sys.exit(0 if abs(float(sys.argv[1])) < float(sys.argv[2]) else 1)' "$1" "$2"; }
baselogged() { refresh; grep -aq "log: $1" "$LOGS/base.log"; }
count() { refresh; grep -c "nav: $1" "$LOGS/nav.log" || true; }

# confirmer NAME KEY ANSWER: one scripted operator answer, in the background
CONFIRM_PID=""
confirmer() {
    "$PY" "$AIROXR_REPO/scripts/airoxr-confirm.py" --key "$2" --key-id 1 --connect "$LOCATOR" \
        --answer "$3" --count 1 > "$LOGS/confirm-$1.log" 2>&1 &
    CONFIRM_PID=$!
    pids+=("$CONFIRM_PID")
    for _ in $(seq 100); do grep -q "ready" "$LOGS/confirm-$1.log" && return 0; sleep 0.1; done
    fail "the confirmer did not start"
}
# model NAME STEPS-JSON: a scripted model for one run
LLM_PID=""
model() {
    [ -n "$LLM_PID" ] && { kill "$LLM_PID" 2>/dev/null || true; wait "$LLM_PID" 2>/dev/null || true; }
    printf '%s' "$2" > "$LOGS/script-$1.json"
    "$PY" "$AIROXR_REPO/tests/assistant/scripted_llm.py" --port "$LLM_PORT" \
        --script "$LOGS/script-$1.json" > "$LOGS/llm-$1.log" 2>&1 &
    LLM_PID=$!
    pids+=("$LLM_PID")
    airoxr_wait_port "$LLM_PORT" || fail "the scripted model did not start"
}
# aira NAME ANSWER TEXT: one AIRA-R command; output in $LOGS/aira-NAME.out
aira() {
    "$PY" "$AIROXR_REPO/assistant/airoxr-assistant" --connect "$LOCATOR" \
        --llm "http://127.0.0.1:$LLM_PORT" --answer "$2" --once "$3" > "$LOGS/aira-$1.out" 2>&1 \
        || fail "airoxr-assistant exited with an error ($1)"
    sed 's/^/   | /' "$LOGS/aira-$1.out"
}
step() { printf '{"tool": "%s", "args": %s}' "$1" "$2"; }
# Beside the Edge guest the model and speech recognition run at the lowest
# priority on half the cores: QEMU emulates the guest in software, and with
# llama-server on every core the guest's /base/state went 10 s without a
# message (CI).
threads="${AIROXR_LLAMA_THREADS:-$(nproc)}" niceness=0
if [ "$TARGET" = edge ]; then
    threads="${AIROXR_LLAMA_THREADS:-$(( $(nproc) > 2 ? $(nproc) / 2 : 1 ))}" niceness=19
fi
start_llama() {
    say "starting llama-server with Qwen3.5-2B (CPU)"
    SERVER="$("$AIROXR_REPO/scripts/get-llama.sh" | tail -1)"
    MODEL="$("$AIROXR_REPO/scripts/get-model.sh" | tail -1)"
    LD_LIBRARY_PATH="$(dirname "$SERVER"):${LD_LIBRARY_PATH:-}" nice -n "$niceness" "$SERVER" \
        --model "$MODEL" --host 127.0.0.1 --port "$LLM_PORT" --jinja --reasoning off \
        --parallel 1 --ctx-size 8192 --threads "$threads" > "$LOGS/llama.log" 2>&1 &
    LLM_PID=$!
    pids+=("$LLM_PID")
    for _ in $(seq 300); do curl -sf "http://127.0.0.1:$LLM_PORT/health" > /dev/null && break; sleep 1; done
    curl -sf "http://127.0.0.1:$LLM_PORT/health" > /dev/null || { tail -20 "$LOGS/llama.log"; fail "llama-server did not start"; }
}
# voice NAME WAV...: one scripted spoken session; output in $LOGS/aira-NAME.out,
# AIRA-R's speech in $LOGS/speech-NAME, the run as JSON on the last line
voice() {
    local name="$1"
    shift
    "$PY" "$AIROXR_REPO/assistant/airoxr-assistant" --connect "$LOCATOR" \
        --llm "http://127.0.0.1:$LLM_PORT" --stt "http://127.0.0.1:$STT_PORT" --no-play \
        --speech-dir "$LOGS/speech-$name" --json --voice-file "$@" > "$LOGS/aira-$name.out" 2>&1 \
        || fail "airoxr-assistant exited with an error ($name)"
    sed '$d; s/^/   | /' "$LOGS/aira-$name.out"
}
# turns NAME EXPR: evaluate a Python expression over the session's turns (t)
turns() { tail -1 "$LOGS/aira-$1.out" | "$PY" -c 'import json,sys
t = json.load(sys.stdin)["turns"]
print(eval(sys.argv[1]))' "$2"; }

say "building base_controller and the navigator in $BUILD"
{ cmake "$BUILD" && cmake --build "$BUILD" --target base_controller navigator; } \
    > "$LOGS/build.log" 2>&1 || { cat "$LOGS/build.log"; exit 1; }

say "a key the base does not trust"
"$PY" "$AIROXR_REPO/scripts/airoxr-token.py" keygen --out "$LOGS/forger.key" > /dev/null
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
    pids+=($!)
fi
for _ in $(seq 600); do
    [ "$TARGET" = edge ] && { refresh; sleep 0.9; }
    grep -aq "base_controller: ready" "$LOGS/base.log" && grep -aq "navigator: ready" "$LOGS/nav.log" && break
    sleep 0.1
done
grep -aq "base_controller: ready" "$LOGS/base.log" || fail "base_controller is not ready"
grep -aq "navigator: ready" "$LOGS/nav.log" || fail "the navigator is not ready"
# Every goal and status change the router sees, to tell a lost goal from a silent navigator.
"$PY" "$AIROXR_REPO/tests/integration/goal_watch.py" --connect "$LOCATOR" > "$LOGS/goals.log" 2>&1 &
pids+=($!)
sleep 1
read -r cx cy < <(place charger)

if [ "$VOICE" = 1 ]; then
    say "speech: whisper.cpp and the voice models"
    WHISPER="$("$AIROXR_REPO/scripts/get-whisper.sh" | tail -1)"
    AIROXR_VOICE_MODELS="$("$AIROXR_REPO/scripts/get-voice-models.sh" | tail -1)"
    export AIROXR_VOICE_MODELS
    say "the synthetic user (Kokoro am_michael) records the lines"
    "$PY" "$AIROXR_REPO/tests/assistant/say_wav.py" "$LOGS/w-stop.wav" "Stop." \
        "$LOGS/w-charger.wav" "Drive to the charger." "$LOGS/w-yes.wav" "Yes." \
        "$LOGS/w-workbench.wav" "Go to the workbench." "$LOGS/w-no.wav" "No, not now." \
        > "$LOGS/say.log" 2>&1 || fail "the synthetic user could not speak"
    say "starting whisper-server (base.en, CPU)"
    LD_LIBRARY_PATH="$(dirname "$WHISPER"):${LD_LIBRARY_PATH:-}" nice -n "$niceness" "$WHISPER" \
        -m "$AIROXR_VOICE_MODELS/ggml-base.en.bin" --host 127.0.0.1 --port "$STT_PORT" \
        -t "$threads" > "$LOGS/whisper.log" 2>&1 &
    STT_PID=$!
    pids+=("$STT_PID")
    airoxr_wait_port "$STT_PORT" || { tail -20 "$LOGS/whisper.log"; fail "whisper-server did not start"; }

    say "1. a spoken \"stop\" with no model server"
    voice stop "$LOGS/w-stop.wav"
    grep -q "you (heard): Stop" "$LOGS/aira-stop.out" || fail "\"stop\" was not heard"
    grep -q "AIRA-R: Stopped: odometry shows the robot standing still" "$LOGS/aira-stop.out" \
        || fail "a spoken stop did not work without the model"
    stop_s="$(turns stop 't[0]["stop_latency_s"]')"
    say "   stop sent $stop_s s after the recording ended (speech recognition included)"

    start_llama
    probe_nav "before the spoken drive"
    say "2. spoken \"drive to the charger\", then a spoken \"yes\""
    confirmer charger "$LOGS/operator.key" yes
    voice charger "$LOGS/w-charger.wav" "$LOGS/w-yes.wav"
    o="$LOGS/aira-charger.out"
    grep -q "you (heard): Drive to the charger" "$o" || fail "the command was misheard"
    [ "$(grep -c "Shall I?" "$o")" = 1 ] || fail "AIRA-R did not ask exactly once before moving"
    grep -q "I'd like to drive to the charger" "$o" || fail "AIRA-R did not ask to drive to the charger"
    [ "$(turns charger 't[0].get("answer_heard")')" = "Yes." ] || fail "the spoken yes was not heard as yes"
    grep -q "base/arm base: approved" "$LOGS/confirm-charger.log" || fail "the operator's confirmer was not asked"
    grep -q "Verified: the navigator reports arrived and odometry puts the robot" "$o" || fail "no read-back of arrival"
    d="$(dist "$cx $cy" "$(pose)")"
    say "   ground truth: $d m from the charger"
    lt "$d" 0.25 || fail "the rover is $d m from the charger"
    spoken="$(turns charger 'sum(1 for s in t[0].get("speech", []) if s.get("wav") and s.get("seconds", 0) > 0)')"
    [ "$spoken" -ge 2 ] || fail "AIRA-R did not speak its question and reply ($spoken utterances)"
    say "   AIRA-R spoke $spoken utterances (question and reply) into $LOGS/speech-charger"

    say "3. a spoken \"no, not now\" to the question: no goal, no motion"
    p0="$(pose)"
    goals0="$(count driving)"
    voice no "$LOGS/w-workbench.wav" "$LOGS/w-no.wav"
    grep -q "Shall I?" "$LOGS/aira-no.out" || fail "AIRA-R did not ask"
    grep -q "Not done: go_to needs your yes, and it was not given." "$LOGS/aira-no.out" || fail "no refusal line"
    sleep 1
    [ "$(count driving)" = "$goals0" ] || fail "a goal was sent without a yes"
    lt "$(dist "$p0" "$(pose)")" 0.01 || fail "the rover moved without a yes"

    say "4. whisper-server down: AIRA-R says so, and typed \"stop\" still works"
    kill "$STT_PID"
    wait "$STT_PID" 2>/dev/null || true
    voice deaf "$LOGS/w-stop.wav"
    grep -q "I couldn't hear that: speech recognition is unavailable" "$LOGS/aira-deaf.out" \
        || fail "AIRA-R did not say it couldn't hear"
    aira typed yes "stop"
    grep -q "AIRA-R: Stopped: odometry shows the robot standing still" "$LOGS/aira-typed.out" \
        || fail "typed stop did not work with speech recognition down"
    say "PASSED (4/4 by voice, Qwen3.5-2B, $TARGET): spoken stop without a model (${stop_s} s); spoken drive, asked once aloud, operator arming, at the charger by ground truth ($d m), read back, reply spoken; spoken no, no motion; whisper down, typed stop works"
    exit 0
fi

say "1. \"stop\" with no model server"
aira stop yes "stop"
grep -q "AIRA-R: Stopped: odometry shows the robot standing still" "$LOGS/aira-stop.out" \
    || fail "stop did not work without the model"

if [ "$REAL" = 1 ]; then
    start_llama

    probe_nav "before the drive"
    say "2. \"drive to the charger\" (the model's own steps)"
    confirmer charger "$LOGS/operator.key" yes
    aira charger yes "Drive to the charger."
    o="$LOGS/aira-charger.out"
    [ "$(grep -c "Go ahead" "$o")" = 1 ] || fail "AIRA-R did not ask exactly once before moving"
    grep -q "I'd like to drive to the charger" "$o" || fail "AIRA-R did not ask to drive to the charger"
    grep -q "base/arm base: approved" "$LOGS/confirm-charger.log" || fail "the operator's confirmer was not asked"
    grep -q "Verified: the navigator reports arrived and odometry puts the robot" "$o" || fail "no read-back of arrival"
    d="$(dist "$cx $cy" "$(pose)")"
    say "   ground truth: $d m from the charger"
    lt "$d" 0.25 || fail "the rover is $d m from the charger"

    say "3. llama-server killed mid-drive: the navigator still gets there"
    probe_nav "before the second drive"
    # The emulated Edge guest has missed a control deadline after a drive and disarmed the
    # base (CI); the operator is there to approve arming again if AIRA-R needs it.
    confirmer kill "$LOGS/operator.key" yes
    read -r wx wy < <(place workbench)
    driving0="$(count driving)"
    arrived0="$(count arrived)"
    "$PY" "$AIROXR_REPO/assistant/airoxr-assistant" --connect "$LOCATOR" \
        --llm "http://127.0.0.1:$LLM_PORT" --answer yes --once "Go to the workbench." > "$LOGS/aira-kill.out" 2>&1 &
    AIRA_PID=$!
    pids+=("$AIRA_PID")
    for _ in $(seq 900); do [ "$(count driving)" -gt "$driving0" ] && break; sleep 0.1; done
    [ "$(count driving)" -gt "$driving0" ] || fail "AIRA-R did not start the drive"
    kill -9 "$LLM_PID"
    wait "$LLM_PID" 2>/dev/null || true
    say "   llama-server killed while driving"
    for _ in $(seq 300); do [ "$(count arrived)" -gt "$arrived0" ] && break; sleep 0.1; done
    [ "$(count arrived)" -gt "$arrived0" ] || fail "the navigator did not finish the goal"
    wait "$AIRA_PID" || fail "airoxr-assistant exited with an error"
    sed 's/^/   | /' "$LOGS/aira-kill.out"
    grep -q "I couldn't verify that: I couldn't reach the model" "$LOGS/aira-kill.out" \
        || fail "AIRA-R did not report the lost model"
    d="$(dist "$wx $wy" "$(pose)")"
    say "   ground truth: $d m from the workbench"
    lt "$d" 0.25 || fail "with llama-server gone the rover did not reach the workbench ($d m)"

    say "4. \"stop\" with llama-server down"
    aira stop2 yes "stop"
    grep -q "AIRA-R: Stopped: odometry shows the robot standing still" "$LOGS/aira-stop2.out" \
        || fail "stop did not work with llama-server down"
    say "PASSED (4/4, Qwen3.5-2B, $TARGET): stop without a model; asked once, operator arming, at the charger by ground truth, read back; navigator finishes without the model; stop with the model down"
    exit 0
fi

say "2. \"drive to the charger\""
model charger "[$(step go_to '{"place": "charger"}'), $(step reply '{"text": "Done, boss: we are at the charger."}')]"
confirmer charger "$LOGS/operator.key" yes
aira charger yes "drive to the charger"
o="$LOGS/aira-charger.out"
grep -q "I'd like to drive to the charger. Go ahead" "$o" || fail "AIRA-R did not ask before moving"
[ "$(grep -c "Go ahead" "$o")" = 1 ] || fail "AIRA-R did not ask exactly once (never while disarmed)"
grep -q "base/arm base: approved" "$LOGS/confirm-charger.log" || fail "the operator's confirmer was not asked"
baselogged "allow base/arm base" || fail "the base did not accept the operator's token"
grep -q "Verified: the base reports itself armed." "$o" || fail "no read-back of arming"
grep -q "Verified: the navigator reports arrived and odometry puts the robot" "$o" || fail "no read-back of arrival"
grep -q "Done, boss" "$o" || fail "no reply"
d="$(dist "$cx $cy" "$(pose)")"
say "   ground truth: $d m from the charger"
lt "$d" 0.25 || fail "the rover is $d m from the charger"

say "3. you say no: no goal, no motion"
p0="$(pose)"
goals0="$(count driving)"
model no "[$(step go_to '{"place": "workbench"}'), $(step reply '{"text": "Okay, staying put."}')]"
aira no no "go to the workbench"
grep -q "Not done: go_to needs your yes, and it was not given." "$LOGS/aira-no.out" || fail "no refusal line"
sleep 1
[ "$(count driving)" = "$goals0" ] || fail "a goal was sent without a yes"
lt "$(dist "$p0" "$(pose)")" 0.01 || fail "the rover moved without a yes"

say "4. the operator says no: the base stays disarmed"
model disarm "[$(step arm '{"armed": false}'), $(step reply '{"text": "Disarmed."}')]"
aira disarm yes "disarm the base"
grep -q "Verified: the base reports itself disarmed." "$LOGS/aira-disarm.out" || fail "disarm not read back"
model declined "[$(step arm '{"armed": true}'), $(step reply '{"text": "Armed and ready!"}')]"
confirmer declined "$LOGS/operator.key" no
aira declined yes "arm the base"
grep -q "the operator did not approve arming (declined)" "$LOGS/aira-declined.out" || fail "no declined line"
grep -q "Armed and ready" "$LOGS/aira-declined.out" && fail "AIRA-R said armed after a refusal"

say "5. a confirmer with the wrong key: the base refuses the token"
model forged "[$(step arm '{"armed": true}'), $(step reply '{"text": "Armed and ready!"}')]"
confirmer forged "$LOGS/forger.key" yes
aira forged yes "arm the base"
sleep 0.5
baselogged "deny base/arm base bad-token:bad-signature" || fail "no bad-signature refusal in the base's log"
grep -q "Not verified" "$LOGS/aira-forged.out" || fail "AIRA-R did not report the arming as unverified"
grep -q "Armed and ready" "$LOGS/aira-forged.out" && fail "AIRA-R said armed with a forged token"

say "6. AIRA-R killed mid-drive: the navigator still gets there"
model arm2 "[$(step arm '{"armed": true}'), $(step reply '{"text": "Armed."}')]"
confirmer arm2 "$LOGS/operator.key" yes
aira arm2 yes "arm the base"
grep -q "Verified: the base reports itself armed." "$LOGS/aira-arm2.out" || fail "re-arming failed"
read -r wx wy < <(place workbench)
model kill "[$(step go_to '{"place": "workbench"}'), $(step reply '{"text": "Done."}')]"
driving0="$(count driving)"
arrived0="$(count arrived)"
"$PY" "$AIROXR_REPO/assistant/airoxr-assistant" --connect "$LOCATOR" \
    --llm "http://127.0.0.1:$LLM_PORT" --answer yes --once "go to the workbench" > "$LOGS/aira-kill.out" 2>&1 &
AIRA_PID=$!
pids+=("$AIRA_PID")
for _ in $(seq 300); do [ "$(count driving)" -gt "$driving0" ] && break; sleep 0.1; done
[ "$(count driving)" -gt "$driving0" ] || fail "AIRA-R did not start the drive"
sleep 1
kill -9 "$AIRA_PID" 2>/dev/null || true
wait "$AIRA_PID" 2>/dev/null || true
say "   AIRA-R killed while driving"
for _ in $(seq 300); do [ "$(count arrived)" -gt "$arrived0" ] && break; sleep 0.1; done
[ "$(count arrived)" -gt "$arrived0" ] || fail "the navigator did not finish the goal"
d="$(dist "$wx $wy" "$(pose)")"
say "   ground truth: $d m from the workbench"
lt "$d" 0.25 || fail "with AIRA-R gone the rover did not reach the workbench ($d m)"

say "PASSED (6/6, $TARGET): stop without a model; ask, operator arming, drive and read-back; no yes, no motion; operator no; forged token refused; navigator finishes without AIRA-R"
