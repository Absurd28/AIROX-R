# SPDX-License-Identifier: Apache-2.0
"""airoxr-assistant: talk to AIRA-R by text or by voice.

  airoxr-assistant [--connect tcp/127.0.0.1:7447] [--llm http://127.0.0.1:8080]
                   [--places FILE] [--log FILE] [--once TEXT [--json]] [--answer yes|no]
                   [--voice | --voice-file WAV [WAV ...]] [--stt URL] [--no-play]

Typing "stop", "halt" or "freeze" (or Ctrl-C) stops the robot at once without the model: it works
when the model server is down. Moving needs your yes here; arming needs the operator's approval
in their confirmer (scripts/airoxr-confirm.py), which holds the operator key. --answer answers
every yes/no question without asking (tests only).

--voice: press Enter to talk and Enter again to stop (push-to-talk); a spoken stop is handled like a
typed one, and a typed line still works. Your spoken yes to a move must be a short yes on its own.
--voice-file: a scripted spoken session for tests: each WAV is a command, except that the WAV
after a question is the answer to it.
"""
from __future__ import annotations

import argparse
import json
import os
import queue
import re
import sys
import threading
import time
from pathlib import Path
from typing import Callable

STOP_RE = re.compile(r"^\s*(?:please\s+)?(stop|halt|freeze)(?:\s+(?:now|it|moving|the\s+(?:robot|rover|base)))?"
                     r"[\s!.]*$", re.I)


def is_stop(text: str) -> bool:
    return bool(STOP_RE.match(text))


def describe(tool: str, args: dict) -> str:
    if tool == "go_to":
        speed = f" at {args['speed_m_s']} m/s" if "speed_m_s" in args else ""
        return f"drive to the {args.get('place')}{speed}"
    if tool == "move" and "distance_m" in args:
        d = args["distance_m"]
        return f"drive {abs(d)} m {'forward' if d > 0 else 'backward'}"
    if tool == "move" and "turn_deg" in args:
        a = args["turn_deg"]
        return f"turn {abs(a)} degrees {'left' if a > 0 else 'right'}"
    return f"run {tool} {json.dumps(args)}"


def stop_now(broker, registry) -> str:
    """The stop shortcut: no model, straight to the broker (so it is logged) and read back."""
    decision, result = broker.execute("stop", {}, origin="stop-shortcut")
    if not result.ok:
        return f"I couldn't verify that: stop failed: {result.error}"
    ok, detail = registry.get("stop").readback({}, result.data)
    return f"Stopped: {detail}." if ok else f"Stop sent, but not verified: {detail}."


class Console:
    """Yes/no questions from the worker thread, answered by lines typed (or spoken) in the main
    thread, by the next scripted recording, or by --answer."""

    def __init__(self, answer: str | None, timeout_s: float = 60.0, voice: bool = False,
                 say: Callable[[str], None] | None = None,
                 next_answer: Callable[[], str | None] | None = None):
        self.answer = answer
        self.timeout_s = timeout_s
        self.voice = voice
        self.say = say
        self.next_answer = next_answer
        self.answers: queue.Queue[str] = queue.Queue()
        self.waiting = threading.Event()

    def _yes(self, line: str) -> bool:
        from .voice import is_yes
        return is_yes(line) if self.voice else line.strip().lower() in ("y", "yes")

    def confirm(self, tool: str, args: dict) -> bool:
        if self.voice:
            question = f"I'd like to {describe(tool, args)}. Shall I?"
            prompt = f"AIRA-R: {question} [say yes]"
        else:
            question = f"I'd like to {describe(tool, args)}. Go ahead?"
            prompt = f"AIRA-R: {question} [y/N]"
        if self.answer is not None:
            print(f"{prompt} {self.answer} (scripted)", flush=True)
            return self.answer == "yes"
        print(prompt, flush=True)
        if self.say is not None:
            self.say(question)
        if self.next_answer is not None:
            line = self.next_answer()
            if line is None:
                print("AIRA-R: no answer, so I won't.", flush=True)
                return False
            return self._yes(line)
        self.waiting.set()
        try:
            line = self.answers.get(timeout=self.timeout_s)
        except queue.Empty:
            print("AIRA-R: no answer, so I won't.", flush=True)
            return False
        finally:
            self.waiting.clear()
        return self._yes(line)


def default_log() -> Path:
    env = os.environ.get("AIROXR_ASSISTANT_LOG")
    if env:
        return Path(env)
    state = os.environ.get("XDG_STATE_HOME") or str(Path.home() / ".local" / "state")
    return Path(state) / "airoxr" / "assistant.log"


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--connect", default=os.environ.get("AIROXR_ZENOH_LOCATOR", "tcp/127.0.0.1:7447"))
    p.add_argument("--llm", default=os.environ.get("AIROXR_LLM_URL", "http://127.0.0.1:8080"))
    p.add_argument("--places", type=Path)
    p.add_argument("--log", type=Path, default=None)
    p.add_argument("--once", help="run one command and exit")
    p.add_argument("--json", action="store_true", help="with --once or --voice-file: print JSON")
    p.add_argument("--answer", choices=("yes", "no"), help="answer yes/no questions (tests only)")
    p.add_argument("--settle", type=float, default=1.0, help="seconds to gather readings first")
    talk = p.add_mutually_exclusive_group()
    talk.add_argument("--voice", action="store_true", help="push-to-talk (Enter to talk, Enter to stop)")
    talk.add_argument("--voice-file", type=Path, nargs="+", metavar="WAV", help="a scripted spoken session")
    p.add_argument("--stt", default=None, help="whisper-server URL (default $AIROXR_STT_URL or :8082)")
    p.add_argument("--no-play", action="store_true", help="write speech to WAV files, do not play it")
    p.add_argument("--speech-dir", type=Path, default=None, help="where spoken replies are written")
    args = p.parse_args(argv)

    from . import tools
    from .agent import AgentRun, RobotAgent
    from .broker import Broker
    from .bus import Bus
    from .llm import LLM
    from .robot import Robot, default_places_path, load_places

    voice = bool(args.voice or args.voice_file)
    turns: list[dict] = []   # for --voice-file --json
    speaker = None
    if voice:
        from .tts import Speaker
        speaker = Speaker(play=not args.no_play, out_dir=args.speech_dir)

    def say(text: str, show: bool = True) -> None:
        """Print a reply in full; speak it without its "Verified:" lines."""
        if show:
            print(f"AIRA-R: {text}", flush=True)
        if speaker is not None:
            from .voice import spoken_text
            result = speaker.say(spoken_text(text))
            if result.get("error") not in (None, "playback off"):
                print(f"(not spoken aloud: {result['error']})", flush=True)
            if turns:
                turns[-1].setdefault("speech", []).append(result)

    console = Console(args.answer, voice=voice, say=(lambda q: say(q, show=False)) if voice else None)
    bus = Bus(args.connect)
    robot = Robot(bus, load_places(args.places or default_places_path()))
    registry = tools.build(robot)
    broker = Broker(registry, args.log or default_log(), confirm=console.confirm)
    agent = RobotAgent(registry, LLM(args.llm), broker)
    time.sleep(args.settle)  # readings arrive at 2-25 Hz

    ears = None
    if voice:
        from .voice import Ears, Transcriber, vocabulary
        try:
            sensors = robot.sensor_names()
        except Exception:  # no readings yet: the places still help
            sensors = []
        ears = Ears(Transcriber(args.stt, prompt=vocabulary(sorted(robot.places), sensors)),
                    names=[*robot.places, *sensors])

    def turn(text: str) -> AgentRun:
        if is_stop(text):
            run = AgentRun(text, outcome="stop", text=stop_now(broker, registry))
        else:
            run = agent.run(text)
        return run

    try:
        if args.once is not None:
            run = turn(args.once)
            print(json.dumps(run.to_dict(), default=str) if args.json else f"AIRA-R: {run.text}", flush=True)
            return 0
        if args.voice_file:
            return _voice_files(args, ears, console, turn, say, turns)
        if voice:
            print("AIRA-R: ready. Press Enter to talk and Enter again to stop; typed lines work too, "
                  "and \"stop\" stops the robot at once.", flush=True)
        else:
            print("AIRA-R: ready. Type a command; \"stop\" stops the robot at once.", flush=True)
        from .voice import Recorder
        recorder = Recorder(Path(args.speech_dir or "/tmp/airoxr-speech") / "recordings") if voice else None
        worker: threading.Thread | None = None
        while True:
            try:
                line = input("you> " if not voice else "you (Enter to talk)> ")
                if voice and not line.strip():
                    recorder.start()
                    print("listening... (Enter to stop)", flush=True)
                    input()
                    wav = recorder.stop()
                    t0 = time.monotonic()
                    heard, why = ears.hear(wav)
                    if heard is None:
                        say(why)
                        continue
                    print(f"you (heard): {heard}", flush=True)
                    line = heard
                else:
                    t0 = time.monotonic()
            except EOFError:
                break
            except KeyboardInterrupt:
                print("", flush=True)
                say(stop_now(broker, registry))
                continue
            if not line.strip():
                continue
            if is_stop(line):
                if console.waiting.is_set():
                    console.answers.put("no")
                result = stop_now(broker, registry)
                say(f"{result}" + (f" (stop sent {time.monotonic() - t0:.2f} s after you finished)"
                                   if voice else ""))
                continue
            if console.waiting.is_set():
                console.answers.put(line)
                continue
            if worker is not None and worker.is_alive():
                say("Still on the last one; say stop to stop it.")
                continue

            def work(text: str = line) -> None:
                say(turn(text).text)

            worker = threading.Thread(target=work, daemon=True)
            worker.start()
        if worker is not None:
            worker.join()
    finally:
        bus.close()
        if speaker is not None:
            speaker.close()
    return 0


def _voice_files(args, ears, console: Console, turn, say, turns: list[dict]) -> int:
    """A scripted spoken session: each recording is a command; the one after a question answers it."""
    files = list(args.voice_file)

    def listen() -> tuple[str | None, str, float]:
        wav = files.pop(0)
        t0 = time.monotonic()
        heard, why = ears.hear(wav)
        print(f"you (heard): {heard if heard is not None else '(nothing)'}", flush=True)
        return heard, why, t0

    def next_answer() -> str | None:
        if not files:
            return None
        heard, _, _ = listen()
        turns[-1]["answer_heard"] = heard
        return heard

    console.next_answer = next_answer
    while files:
        turns.append({"file": str(files[0])})
        heard, why, t0 = listen()
        turns[-1]["heard"] = heard
        if heard is None:
            turns[-1].update(outcome="not-heard", text=why)
            say(why)
            continue
        run = turn(heard)
        if run.outcome == "stop":
            turns[-1]["stop_latency_s"] = round(time.monotonic() - t0, 3)
        turns[-1].update(run.to_dict())
        say(run.text)
    if args.json:
        print(json.dumps({"turns": turns}, default=str), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
