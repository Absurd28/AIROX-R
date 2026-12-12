# SPDX-License-Identifier: Apache-2.0
"""airoxr-assistant: talk to AIRA-R by text.

  airoxr-assistant [--connect tcp/127.0.0.1:7447] [--llm http://127.0.0.1:8080]
                   [--places FILE] [--log FILE] [--once TEXT [--json]] [--answer yes|no]

Typing "stop", "halt" or "freeze" (or Ctrl-C) stops the robot at once without the model: it works
when the model server is down. Moving needs your yes here; arming needs the operator's approval
in their confirmer (scripts/airoxr-confirm.py), which holds the operator key. --answer answers
every yes/no question without asking (tests only).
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
    """Yes/no questions from the worker thread, answered by lines typed in the main thread."""

    def __init__(self, answer: str | None, timeout_s: float = 60.0):
        self.answer = answer
        self.timeout_s = timeout_s
        self.answers: queue.Queue[str] = queue.Queue()
        self.waiting = threading.Event()

    def confirm(self, tool: str, args: dict) -> bool:
        question = f"AIRA-R: I'd like to {describe(tool, args)}. Go ahead? [y/N]"
        if self.answer is not None:
            print(f"{question} {self.answer} (scripted)", flush=True)
            return self.answer == "yes"
        print(question, flush=True)
        self.waiting.set()
        try:
            line = self.answers.get(timeout=self.timeout_s)
        except queue.Empty:
            print("AIRA-R: no answer, so I won't.", flush=True)
            return False
        finally:
            self.waiting.clear()
        return line.strip().lower() in ("y", "yes")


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
    p.add_argument("--json", action="store_true", help="with --once: print the run as JSON")
    p.add_argument("--answer", choices=("yes", "no"), help="answer yes/no questions (tests only)")
    p.add_argument("--settle", type=float, default=1.0, help="seconds to gather readings first")
    args = p.parse_args(argv)

    from . import tools
    from .agent import AgentRun, RobotAgent
    from .broker import Broker
    from .bus import Bus
    from .llm import LLM
    from .robot import Robot, default_places_path, load_places

    console = Console(args.answer)
    bus = Bus(args.connect)
    robot = Robot(bus, load_places(args.places or default_places_path()))
    registry = tools.build(robot)
    broker = Broker(registry, args.log or default_log(), confirm=console.confirm)
    agent = RobotAgent(registry, LLM(args.llm), broker)
    time.sleep(args.settle)  # readings arrive at 2-25 Hz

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
        print("AIRA-R: ready. Type a command; \"stop\" stops the robot at once.", flush=True)
        worker: threading.Thread | None = None
        while True:
            try:
                line = input("you> ")
            except EOFError:
                break
            except KeyboardInterrupt:
                print(f"\nAIRA-R: {stop_now(broker, registry)}", flush=True)
                continue
            if not line.strip():
                continue
            if is_stop(line):
                if console.waiting.is_set():
                    console.answers.put("no")
                print(f"AIRA-R: {stop_now(broker, registry)}", flush=True)
                continue
            if console.waiting.is_set():
                console.answers.put(line)
                continue
            if worker is not None and worker.is_alive():
                print("AIRA-R: still on the last one; say stop to stop it.", flush=True)
                continue

            def work(text: str = line) -> None:
                print(f"AIRA-R: {turn(text).text}", flush=True)

            worker = threading.Thread(target=work, daemon=True)
            worker.start()
        if worker is not None:
            worker.join()
    finally:
        bus.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
