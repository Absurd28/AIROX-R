#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check msggen's ROS 2 type hashes (RIHS01) against rosbags and ROS 2.

rmw_zenoh puts the type hash in every key, so a wrong hash means stock ROS 2
nodes never see our messages. For every .msg file in msgs/ and tests/msgs/:
  1. msggen's hash equals rosbags' hash_rihs01 (an independent implementation);
  2. the generated header carries that hash (when --gen-dir is given).
And std_msgs/String's hash equals the value ROS 2 itself publishes, and every
message in a standard ROS 2 package (std_msgs, geometry_msgs, sensor_msgs, nav_msgs,
builtin_interfaces) hashes the same as ROS 2 Lyrical's own definition in
rosbags' type store, so ours cannot drift from the real one.

  check_type_hashes.py [--gen-dir BUILD/tests/generated]
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

from rosbags.typesys import Stores, get_typestore, get_types_from_msg

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts" / "msggen"))
import msggen  # noqa: E402

# The hash of std_msgs/msg/String as ROS 2 (Iron and later) reports it, e.g. in
# rmw_zenoh keys: 0/chatter/std_msgs::msg::dds_::String_/RIHS01_df66...
ROS2_STRING_HASH = "RIHS01_df668c740482bbd48fb39d76a70dfd4bd59db1288021743503259e948f6b1a18"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--gen-dir", type=Path, help="msggen output to check for the hash too")
    args = ap.parse_args()

    paths = sorted(ROOT.glob("msgs/*/msg/*.msg")) + sorted(ROOT.glob("tests/msgs/*/msg/*.msg"))
    msgs = [msggen.parse_msg(p) for p in paths]
    by_name = {m.full_name: m for m in msgs}

    store = get_typestore(Stores.EMPTY)  # already holds builtin_interfaces
    for m in msgs:
        name = msggen.ros_type_name(m.full_name)
        if name not in store.fielddefs:
            store.register(get_types_from_msg(m.path.read_text(encoding="utf-8"), name))

    bad = 0
    for m in msgs:
        name = msggen.ros_type_name(m.full_name)
        ours = msggen.type_hash(m, by_name)
        theirs = store.hash_rihs01(name)
        if ours != theirs:
            print(f"{name}: msggen {ours} != rosbags {theirs}", file=sys.stderr)
            bad += 1
        if args.gen_dir:
            header = msggen.output_path(args.gen_dir, m)
            if f'kTypeHash = "{ours}"' not in header.read_text(encoding="utf-8"):
                print(f"{header}: does not carry {ours}", file=sys.stderr)
                bad += 1
    print(f"type hashes: {len(msgs) - bad}/{len(msgs)} match rosbags")

    lyrical = get_typestore(Stores.ROS2_LYRICAL)
    standard = ("builtin_interfaces/", "std_msgs/", "geometry_msgs/", "sensor_msgs/",
                "diagnostic_msgs/", "nav_msgs/")
    checked = 0
    for m in msgs:
        if not m.full_name.startswith(standard):
            continue
        name = msggen.ros_type_name(m.full_name)
        if name not in lyrical.fielddefs:
            print(f"{name}: not in ROS 2 Lyrical", file=sys.stderr)
            bad += 1
            continue
        if msggen.type_hash(m, by_name) != lyrical.hash_rihs01(name):
            print(f"{name}: differs from ROS 2 Lyrical's definition", file=sys.stderr)
            bad += 1
        checked += 1
    print(f"standard types: {checked} checked against ROS 2 Lyrical")

    string = by_name.get("std_msgs/String")
    if string is None or msggen.type_hash(string, by_name) != ROS2_STRING_HASH:
        print("std_msgs/String: hash differs from ROS 2's published value", file=sys.stderr)
        bad += 1
    else:
        print("std_msgs/String: matches ROS 2's published hash")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
