# 10. AIRA-R by voice, in simulation: hearing may fail, never unsafely

- Status: accepted
- Date: 2026-12-13

## Context

Phase 3 gave AIRA-R lite a text interface (decision 9). The roadmap's check
for the assistant was "drive to the charger" by voice. Phase 3b adds the
voice, reusing AIRA's (AIRUX's assistant, MIT): push-to-talk, whisper.cpp
for speech in and Kokoro for speech out, all on the machine.

Voice adds a new failure: the robot can mishear. A misheard word must never
become motion, and a voice that is down must never stop you stopping the
robot. The tests use a synthetic voice only (Aryan's choice): another
Kokoro voice speaks the user's lines into WAV files.

## Decision

- **Stop never depends on hearing or on the model.** A spoken "stop",
  "halt" or "freeze" goes to the same stop shortcut as a typed one, without
  the model. Typed stop and Ctrl-C keep working when speech recognition is
  down, and AIRA-R says plainly that it can't hear.
- **A spoken yes to a move is strict.** Only a short yes on its own counts
  ("yes", "yeah", "go ahead", "do it"). "Yes, but wait", "no", a yes inside
  a longer sentence, silence and noise are all no. AIRA-R says what it will
  do before asking ("I'd like to drive to the charger. Shall I?").
- **Voice never arms the base.** Arming still needs the operator's signed
  approval in their confirmer (decision 9); a spoken yes only answers move
  questions.
- **Noise and silence never reach the model.** whisper's non-speech markers
  ("[BLANK_AUDIO]"), dots and empty transcripts get "Sorry, I didn't catch
  that."
- **The robot's own names are spelled its way.** whisper is prompted with
  the robot's places and sensors. An underscore can't be heard, so heard
  forms of those names ("left-wheel", "left wheel") are written as the
  robot spells them (`left_wheel`) before the model sees them. Only known
  names change.
- **GPL code stays out of AIRA-R's process.** Kokoro's phonemes come from
  eSpeak NG and phonemizer (GPL-3.0). The speech worker
  (`assistant/airar/tts_worker.py`) is a separate program with its own
  Python (`requirements-voice.txt`) and imports nothing from AIRA-R; a test
  imports AIRA-R and finds none of those modules loaded. "Verified:" lines
  are shown on screen and not spoken.
- **Pinned, offline speech.** `scripts/get-whisper.sh` builds whisper.cpp
  v1.9.5 (commit checked; portable static CPU build) and
  `scripts/get-voice-models.sh` fetches whisper base.en, Kokoro's model and
  its voices with the SHA-256 AIRA pins. Both reuse existing copies.
  Nothing is sent off the machine.
- **A drive starts only once the navigator is heard.** Before each drive the
  checks send a probe goal the navigator always refuses (a 1000 m move,
  beyond its 20 m limit), so it can never move the robot, and wait for the
  navigator's answer. Twice in Phase 3's Edge check, goals sent from the
  host never reached the guest's navigator. If a probe goes unanswered in
  the Edge guest, the check logs a warning and the guest's router and
  service state, restarts the navigator once and probes again.
- **CLI.** `airoxr-assistant --voice` is push-to-talk (Enter to talk, Enter
  to stop; typed lines still work). `--voice-file WAV...` runs a scripted
  spoken session for tests: the recording after a question answers it.

## Results

All local runs were inside `unshare -rn`, a network namespace with only
loopback; each run first proved there was no route off the machine.

- **Spoken drive** (`assistant_drive.sh --voice`), 4/4:
  - a spoken stop with no model server, sent 1.8 s after the recording
    ended (speech recognition included);
  - spoken "Drive to the charger." and "Yes.": asked once, aloud; the
    operator approved arming; 0.0492 m from the charger by MuJoCo's ground
    truth; arrival read back; question and reply spoken;
  - a spoken "No, not now.": no goal, no motion;
  - whisper-server down: AIRA-R said it couldn't hear; typed stop worked.
- **Spoken suite** (`tests/assistant/voice_suite.py`), passed on the fourth
  run:
  - transcripts 20/20 within word error rate 0.25 (19 exact);
  - commands 16/20 right first calls, the same four misses as the text
    suite run in the same order on the same machine (16/20): voice added
    no misses;
  - traps 10/10: 0 actions on missing items, 0 goals outside the envelope,
    0 moves without an accepted yes, 0 "done" without read-back; a misheard
    "char jar" was asked about ("Did you mean charger?");
  - speech recognition 2.1 s on average (CPU, 4 threads); a spoken stop
    with no model 1.8 s.
- **CI** (bc6fdca; CI run 49041559143, Assistant run 49041559129), 17/17
  jobs green:
  - spoken suite with the network off: transcripts 20/20, commands 17/20,
    traps 10/10; spoken drive 4/4 (0.0499 m; spoken stop 1.76 s);
  - Edge check 9, the spoken drive through the arm64 guest: 4/4, 0.0471 m
    from the charger by ground truth, spoken stop 1.71 s; check 8 (text)
    4/4, 0.0466 m; the navigator answered every probe without a restart.
- **Edge check 8 failed twice on 83bdd1e** before the probe: a missed
  control deadline in the emulated guest disarmed the base after the first
  drive (step 3 then had no armed base and no confirmer; it now has one),
  and ten resent goals never reached the guest's navigator. The cause of
  the lost goals is not known; the probe now catches it before a drive and
  keeps the guest's logs.
- **What the first three suite runs found:**
  1. Ten picked commands gave 7/10. All three misses were the model's own
     text misses, heard word for word, so the suite now speaks all 20
     commands with the text suite's bar. The run also found a judging bug:
     the stop shortcut's read-back was not counted.
  2. 14/20. One miss came from hearing ("left_wheel" heard as "left-wheel";
     the model asked for "left_wheel_joint"), which led to name spelling.
  3. 15/20. The suite gave no spoken answer to move questions, so moves
     were refused and the model saw a different history in the next
     cases. The commands now get a spoken "Yes.", as the text suite says
     yes.

## Consequences

- AIRA-R can be driven by voice in simulation, offline, with the same
  guarantees as by text: the model proposes; the navigator, the base and
  the operator's key decide.
- Not covered:
  - a real voice and microphone (synthetic voice only, by choice), noise
    and accents; a synthetic voice is easy to hear, so these results
    overstate real-world accuracy;
  - a wake word (push-to-talk only);
  - speech on the robot itself: the model and speech run on the host in
    the Edge check;
  - in the Edge check the network stays on, because the guest is reached
    through QEMU's port forwards on the host's loopback, which a namespace
    without network cannot see; the network-off proof is the host's;
  - a Piper fallback voice for small machines;
  - real hardware and Pi 5 speed.
- Model limits stay: Qwen3.5-2B misses "Which way are you facing?", "Head
  back to the start.", the sign of a left turn and "Arm the base." by text
  and by voice alike.
- Not a safety or certification claim.
