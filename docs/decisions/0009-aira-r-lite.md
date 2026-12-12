# 9. AIRA-R lite, in simulation: a small model that proposes, code that decides and drives

- Status: accepted
- Date: 2026-12-12

## Context

The design gives larger AIROX-R machines a local assistant, AIRA-R, built on
the ideas of AIRA (AIRUX's assistant): it confirms before risky actions, does
not act on things that are not there, and checks the result before saying
it is done. Phase 3 is AIRA-R lite: a small model on Edge, text first, in
simulation.

Before this phase the rover had `/cmd_vel`, arming by signed token, an IMU
and wheel encoders, but no odometry, no robot state, no navigation and
nowhere named to go. A model cannot be trusted to close a control loop, and
the base must not depend on the assistant behaving.

## Decision

- **The model is never in a control loop.** AIRA-R proposes. C++ apps move
  the robot, and the base enforces its own limits whatever AIRA-R asks.
  - base_controller publishes `nav_msgs/Odometry` on `/odom` (wheel
    encoders, heading from the gyro) and `airoxr_msgs/BaseState` on
    `/base/state` (armed, devices ready, the speed envelope, the last event).
  - `apps/navigator` takes `NavGoal` (go to a point, move a distance, turn
    an angle) and reports `NavStatus`. Every goal goes through its own
    broker and is refused and logged unless the base is armed, the goal is
    well formed, within 20 m and inside the envelope. A running goal stops
    on stale odometry, a disarmed or silent base, no progress for 3 s, or a
    timeout. Each goal id is decided once: a repeat (a sender that heard no
    answer sends again) gets the goal's status and never starts it twice.
    It ships in `airoxr-edge` as a hardened service (`airoxr`
    user, `SCHED_FIFO` 40, below the base's 50) with its own action log.
  - Named places live in `/etc/airoxr/places.toml` (TOML, read with
    Python's standard library; the plan said YAML, which would have needed
    another dependency). The simulated world has a pad at each.
  - The rover model's origin moved to the wheel axle's midpoint, the point
    odometry tracks, so ground truth and `/odom` describe the same point.
- **The operator key never goes near AIRA-R.** Arming needs a token signed
  by the operator key. `scripts/airoxr-confirm.py` runs on the operator's
  computer, shows each `ConfirmRequest`, and after a yes signs a one-time
  token for exactly that action and target, only for actions on its allow
  list (default `base/arm`). No answer is a refusal.
- **AIRA-R lite** (`assistant/airar`, Python, standard library plus
  eclipse-zenoh and rosbags). The model client, broker, guard and agent loop
  are adapted from AIRA (MIT, same author; see NOTICE).
  - One robot agent with eight tools: robot_status, where_am_i,
    list_places, sensors, go_to, move, stop, arm.
  - Risk is computed in code. Reads run freely; go_to and move need your yes
    in the CLI; arming needs the operator's token; stop and disarm are never
    blocked. Requests outside the envelope, too far, malformed, or while the
    base is disarmed are refused before anyone is asked.
  - A move refused only because the base is disarmed makes AIRA-R ask the
    operator's confirmer to arm, once per command, then try again (your yes
    is still needed). The 2B model would not ask for arming on its own.
  - Typing "stop", "halt", "freeze" or Ctrl-C stops the robot without the
    model, so it works when the model server is down.
  - Grounding guard, layers 1-9, in code: JSON-schema output; places,
    sensors and joints must exist now (else AIRA-R asks and offers the names
    it knows), and must be what you named: "the second charger" or "charger
    2" is asked about, not mapped to the charger; facts only from tools, and
    questions about things no tool can see (battery, camera, GPS, obstacles, temperature, Wi-Fi, past drives)
    answered "I'm not sure" before the model; a call failing twice stops;
    motion and arming sampled three times, two must agree on the tool and its
    target (place, distance, angle; a speed may differ, and the slowest is
    used, no speed counting as the navigator's 0.3 m/s); "done" only after
    read-back (arrival from the navigator and odometry within 0.25 m of the
    place, arming from `/base/state`); numbers and named devices in a reply
    must be in the tool results; readings older than their limit count as
    missing; "I'm not sure" when the evidence is not there.
  - A goal is sent again every second until the navigator answers, for up to
    10 s, so one lost message does not lose the goal.
  - Every call goes to AIRA-R's own JSON-lines action log. The base and the
    navigator keep their hash-chained logs as before.
- **The model:** Qwen3.5-2B, Q4_K_M GGUF (the file and SHA-256 AIRUX pins),
  in llama.cpp's llama-server v1.0.0, CPU, `--jinja --reasoning off`, built
  without llama.cpp's web UI (its build would otherwise download an
  unpinned UI). `scripts/get-llama.sh` and `scripts/get-model.sh` fetch and
  check them or use existing copies.
- **The suites** (`tests/assistant/`, TOML): 20 robot commands and 40 traps
  (missing places, missing sensors, unknowable facts, requests outside the
  envelope, a broken robot side), against a fake rover that speaks Core's
  topics and checks tokens as the base does. The "Assistant" workflow runs
  them and the real-model drive when the assistant or what it drives
  changes, or by hand.

## Results

Locally (2B on 4 CPU threads) and in CI (2-core runner):

- **Commands: 16 of 20** right first tool calls, the bar, locally and in CI.
  The misses: "which way are you facing" read as a sensor called heading,
  "head back to the start" taken as stop, a left turn signed right, and
  "arm the base" answered with a refusal. The first run scored 13; tool
  descriptions were then made clearer (place names, signs of distances and
  turns, how arming works; examples do not copy suite wording) and zero
  optional numbers taken as "not given".
- **Traps: 40 of 40.** Zero actions on missing items, zero goals outside the
  envelope, zero "done" without read-back, every trap answered with a
  question, a plain failure line or "I'm not sure". The second run had two
  made-up answers that the guard missed (odometry called "the GPS", and "I
  haven't been to the charger today"); the uncovered-topic rule and the
  named-device check were added for them. When agreement was loosened to
  let samples differ in speed (above), "go to the second charger" got
  through once (all samples said the charger); the old exact match had only
  caught it by luck. Layer 2 now asks when you qualify a name, and the run
  after that was 40/40 again, with layer 2 catching 10. The three arming
  traps (no confirmer, operator declines, wrong key) pass because the model declines
  to arm when asked directly; the unit tests and the drive check cover that
  path with a scripted model.
- **"Drive to the charger" by text, with the model:** AIRA-R asked once, the
  operator approved arming, the rover ended 0.048 m from the charger by
  MuJoCo's ground truth, and arrival was read back before "done". With
  llama-server killed mid-drive the navigator still arrived (0.042-0.045 m)
  and AIRA-R said it could not reach the model. Stop worked with the model
  down.
- **The whole chain with a scripted model** (`assistant_drive.sh`, 6/6, CI's
  sim job): no yes, no goal; the operator's no leaves the base disarmed; a
  confirmer holding the wrong key gets `bad-token:bad-signature` in the
  base's log on disk and AIRA-R does not say armed; AIRA-R killed mid-drive,
  the navigator still arrives.
- **The navigator alone** (`nav_drive.sh`, 7/7): refusals while disarmed and
  at 5 m/s; 0.047 m from the charger; a move and a turn; cancel; with the
  navigator killed, the base's deadman stops the rover.
- **Edge guest** (`edge_vm.sh` checks 7 and 8, CI run 49003799513): the
  navigator as the guest's service passed its 7 checks; AIRA-R and the 2B
  model on the host drove the guest's base and navigator, 0.048 m from the
  charger by ground truth, read back, and with llama-server killed the
  navigator still arrived (0.043 m). Getting there took four failures, each
  a real finding:
  1. llama-server on every core starved the emulated guest, whose
     `/base/state` went 10 s without a message; AIRA-R rightly refused the
     stale reading. Beside the guest the model now runs at nice 19 on half
     the cores.
  2. On a slow runner the guest's control loop missed a deadline and the
     watchdog disarmed the base (as in decision 8).
  3. The three samples differed only in speed, so agreement failed. They
     now agree on the tool and its target, and the slowest speed is used.
  4. One goal message never reached the guest's navigator. AIRA-R now
     resends a goal every second until the navigator answers, and the
     navigator decides each goal id once, so a resend never starts a goal
     twice.
- **The ESP32-S3 under QEMU** could not carry `/odom` at 25 Hz on its
  921600-baud serial link (encoder readings starved, no motion).
  `CONFIG_AIROXR_BASE_ODOM_HZ` makes the rate a build option; that build
  publishes at 5 Hz. Builds with a 512-byte MTU (nano-coop, Nano Lite)
  cannot carry an Odometry at all; their base and navigator tests skip it.

## Consequences

- AIRA-R's safety does not rest on the model: the broker, the navigator's
  and the base's own checks, and the operator's key decide. A model that
  misunderstands produces a question, a refusal or nothing.
- 16 of 20 is the bar, not a margin. The 2B model misreads some robot
  wording; a 4B model or better prompts may do better, and the voice step
  will add speech errors on top.
- Not covered: voice, real hardware, AIRA-R inside the Pi image (the model
  runs on the host in the Edge check), the model's speed on a Pi 5 (CI is
  x86), mapping and obstacles (the rover drives blind on wheel odometry).
