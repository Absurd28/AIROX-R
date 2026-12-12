#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Print every /nav/goal and every change of /nav/status seen on a router.

For the integration checks: run beside a drive to see whether a goal reached the
router at all, and what the navigator answered.

    tests/integration/goal_watch.py --connect tcp/127.0.0.1:7447
"""
from __future__ import annotations

import argparse
import signal
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "assistant"))
from airar.bus import Bus  # noqa: E402

STATES = {0: "idle", 1: "driving", 2: "arrived", 3: "failed", 4: "cancelled"}


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--connect", required=True, help="the router, e.g. tcp/127.0.0.1:7447")
    args = p.parse_args()
    start = time.monotonic()
    last: list[tuple] = [()]

    def say(text: str) -> None:
        print(f"{time.monotonic() - start:8.2f} {text}", flush=True)

    def on_goal(g) -> None:
        say(f"goal {g.id} kind {g.kind} label {g.label!r} speed {g.speed:.2f}")

    def on_status(s) -> None:
        now = (s.id, int(s.state), s.reason)
        if now != last[0]:
            last[0] = now
            say(f"status {s.id} {STATES.get(int(s.state), s.state)} {s.reason}")

    bus = Bus(args.connect)
    bus.subscribe("/nav/goal", "airoxr_msgs/msg/NavGoal", on_goal)
    bus.subscribe("/nav/status", "airoxr_msgs/msg/NavStatus", on_status)
    say(f"watching /nav/goal and /nav/status on {args.connect}")
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        return 0
    finally:
        bus.close()


if __name__ == "__main__":
    raise SystemExit(main())
