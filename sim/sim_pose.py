#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Print the simulated robot's ground-truth pose once: "x y yaw" (m, m, rad).

Reads airoxr/sim/<robot>/pose, which sim/airoxr_sim.py publishes at 100 Hz.
Exits 1 if no pose arrives within the timeout.

  sim_pose.py --connect tcp/127.0.0.1:7447 [--robot rover] [--timeout 5]
"""
from __future__ import annotations

import argparse
import sys
import threading

from airoxr_sim import make_typestore, open_session


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--connect", required=True)
    ap.add_argument("--robot", default="rover")
    ap.add_argument("--timeout", type=float, default=5.0)
    args = ap.parse_args()

    store = make_typestore()
    got = threading.Event()
    pose: list[float] = []

    def on_sample(sample) -> None:
        if got.is_set():
            return
        msg = store.deserialize_cdr(sample.payload.to_bytes(), "airoxr_msgs/msg/SimPose")
        pose.extend([msg.x, msg.y, msg.yaw])
        got.set()

    session = open_session(args.connect)
    sub = session.declare_subscriber(f"airoxr/sim/{args.robot}/pose", on_sample)
    ok = got.wait(args.timeout)
    sub.undeclare()
    session.close()
    if not ok:
        print("sim_pose: no pose received", file=sys.stderr)
        return 1
    print(f"{pose[0]:.4f} {pose[1]:.4f} {pose[2]:.4f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
