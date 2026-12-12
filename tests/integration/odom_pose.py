#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Print the base's wheel odometry once: "x y yaw" (m, m, rad).

Reads /odom (nav_msgs/msg/Odometry), which apps/base_controller publishes
under rmw_zenoh's key scheme, and decodes it with ROS 2 Lyrical's own type
definitions (rosbags). Exits 1 if nothing arrives within the timeout.

  odom_pose.py --connect tcp/127.0.0.1:7447 [--timeout 5]
"""
from __future__ import annotations

import argparse
import math
import sys
import threading
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "sim"))
from airoxr_sim import open_session  # noqa: E402
from rosbags.typesys import Stores, get_typestore  # noqa: E402

KEY = "*/odom/nav_msgs::msg::dds_::Odometry_/*"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--connect", required=True)
    ap.add_argument("--timeout", type=float, default=5.0)
    args = ap.parse_args()

    store = get_typestore(Stores.ROS2_LYRICAL)
    got = threading.Event()
    pose: list[float] = []

    def on_sample(sample) -> None:
        if got.is_set():
            return
        m = store.deserialize_cdr(sample.payload.to_bytes(), "nav_msgs/msg/Odometry")
        q = m.pose.pose.orientation
        yaw = math.atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z))
        pose.extend([m.pose.pose.position.x, m.pose.pose.position.y, yaw])
        got.set()

    session = open_session(args.connect)
    sub = session.declare_subscriber(KEY, on_sample)
    ok = got.wait(args.timeout)
    sub.undeclare()
    session.close()
    if not ok:
        print("odom_pose: no /odom received", file=sys.stderr)
        return 1
    print(f"{pose[0]:.4f} {pose[1]:.4f} {pose[2]:.4f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
