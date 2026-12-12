#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check that the navigator hears goals on a router, with a goal it always refuses.

The probe asks for a 1000 m move, far beyond the navigator's 20 m limit, so it is refused
(and logged) whether or not the base is armed: it can never drive the robot. The navigator
answers every goal on /nav/status with the goal's id; the probe is sent once a second until
that answer comes. A refused goal replaces one in progress, so run it only while nothing drives.

    tests/integration/nav_probe.py --connect tcp/127.0.0.1:7447 [--timeout 15]

Exit 0 with how long the answer took; 1 when no answer came.
"""
from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "assistant"))
from airar.bus import Bus  # noqa: E402

PROBE_M = 1000.0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--connect", required=True)
    p.add_argument("--timeout", type=float, default=15.0)
    args = p.parse_args()
    gid = f"probe-{int(time.time() * 1000) % 10**9}"
    bus = Bus(args.connect)
    bus.subscribe("/nav/status", "airoxr_msgs/msg/NavStatus")
    try:
        time.sleep(0.5)  # let the subscription and the publisher be declared
        t0 = time.monotonic()
        sent = 0
        while time.monotonic() - t0 < args.timeout:
            g = bus.make("airoxr_msgs/msg/NavGoal", id=gid, kind=1, distance=PROBE_M, label="probe")
            bus.publish("/nav/goal", "airoxr_msgs/msg/NavGoal", g)
            sent += 1
            s = bus.wait_for("/nav/status", lambda m: m.id == gid, 1.0)
            if s is not None:
                print(f"nav_probe: the navigator answered {gid} ({s.reason or s.state}) "
                      f"after {time.monotonic() - t0:.1f} s, {sent} sent", flush=True)
                return 0
        print(f"nav_probe: no answer to {gid} in {args.timeout:.0f} s ({sent} sent)", flush=True)
        return 1
    finally:
        bus.close()


if __name__ == "__main__":
    raise SystemExit(main())
