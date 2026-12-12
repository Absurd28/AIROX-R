#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check AIROX-R's CDR encoding against rosbags, an independent implementation.

For each sample message, rosbags serialises the same values that
tests/sample_msgs.hpp fills in. The check passes only if:
  1. msg_golden's C++ encoding is byte-for-byte identical to rosbags', and
  2. msg_golden decodes rosbags' bytes back to exactly the sample.

  check_cdr_against_rosbags.py --golden PATH/TO/msg_golden [--mutate]

--mutate changes one sample value on the Python side; the check must then fail.
"""
from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

import numpy as np
from rosbags.typesys import Stores, get_typestore, get_types_from_msg

ROOT = Path(__file__).resolve().parent.parent
MSG_FILES = {
    "airoxr_msgs/msg/ActionRecord": ROOT / "msgs/airoxr_msgs/msg/ActionRecord.msg",
    "airoxr_test_msgs/msg/Inner": ROOT / "tests/msgs/airoxr_test_msgs/msg/Inner.msg",
    "airoxr_test_msgs/msg/AllTypes": ROOT / "tests/msgs/airoxr_test_msgs/msg/AllTypes.msg",
}


def make_store():
    store = get_typestore(Stores.EMPTY)  # has builtin_interfaces/msg/Time
    for name, path in MSG_FILES.items():
        store.register(get_types_from_msg(path.read_text(encoding="utf-8"), name))
    return store


def lyrical_samples():
    """Standard ROS 2 types, built from ROS 2 Lyrical's own definitions."""
    store = get_typestore(Stores.ROS2_LYRICAL)
    T = store.types
    Time = T["builtin_interfaces/msg/Time"]
    Header = T["std_msgs/msg/Header"]
    Vector3 = T["geometry_msgs/msg/Vector3"]
    Quaternion = T["geometry_msgs/msg/Quaternion"]
    cov = np.zeros(9, dtype=np.float64)
    imu = T["sensor_msgs/msg/Imu"](
        header=Header(stamp=Time(sec=12, nanosec=500000000), frame_id="imu_link"),
        orientation=Quaternion(x=0.0, y=0.0, z=0.0, w=1.0),
        orientation_covariance=np.array([-1.0] + [0.0] * 8, dtype=np.float64),
        angular_velocity=Vector3(x=0.25, y=-0.5, z=1.0),
        angular_velocity_covariance=cov,
        linear_acceleration=Vector3(x=0.0, y=0.125, z=9.75),
        linear_acceleration_covariance=np.array([0.5] * 9, dtype=np.float64),
    )
    joint_state = T["sensor_msgs/msg/JointState"](
        header=Header(stamp=Time(sec=3, nanosec=7), frame_id=""),
        name=["left_wheel", "right_wheel"],
        position=np.array([1.5, -2.25], dtype=np.float64),
        velocity=np.array([0.5, 0.5], dtype=np.float64),
        effort=np.array([], dtype=np.float64),
    )
    twist = T["geometry_msgs/msg/Twist"](
        linear=Vector3(x=0.3, y=0.0, z=0.0), angular=Vector3(x=0.0, y=0.0, z=-1.5))
    KeyValue = T["diagnostic_msgs/msg/KeyValue"]
    diagnostics = T["diagnostic_msgs/msg/DiagnosticArray"](
        header=Header(stamp=Time(sec=1765400000, nanosec=250000000), frame_id=""),
        status=[T["diagnostic_msgs/msg/DiagnosticStatus"](
            level=1, name="nano_lite: health", message="low heap",
            hardware_id="esp8266-00a1b2c3",
            values=[KeyValue(key="uptime_s", value="3600"), KeyValue(key="free_heap", value="9120"),
                    KeyValue(key="led", value="on")])],
    )
    Point = T["geometry_msgs/msg/Point"]
    diag6 = np.array([0.01 if i % 7 == 0 else 0.0 for i in range(36)], dtype=np.float64)
    odometry = T["nav_msgs/msg/Odometry"](
        header=Header(stamp=Time(sec=40, nanosec=250000000), frame_id="odom"),
        child_frame_id="base_link",
        pose=T["geometry_msgs/msg/PoseWithCovariance"](
            pose=T["geometry_msgs/msg/Pose"](position=Point(x=1.25, y=-0.5, z=0.0),
                                             orientation=Quaternion(x=0.0, y=0.0, z=0.5, w=0.75)),
            covariance=diag6),
        twist=T["geometry_msgs/msg/TwistWithCovariance"](
            twist=T["geometry_msgs/msg/Twist"](linear=Vector3(x=0.3, y=0.0, z=0.0),
                                               angular=Vector3(x=0.0, y=0.0, z=-0.125)),
            covariance=diag6 * 2.0),
    )
    boolean = T["std_msgs/msg/Bool"](data=True)
    return store, {
        "diagnostics": (diagnostics, "diagnostic_msgs/msg/DiagnosticArray"),
        "bool": (boolean, "std_msgs/msg/Bool"),
        "imu": (imu, "sensor_msgs/msg/Imu"),
        "joint_state": (joint_state, "sensor_msgs/msg/JointState"),
        "twist": (twist, "geometry_msgs/msg/Twist"),
        "odometry": (odometry, "nav_msgs/msg/Odometry"),
    }


def samples(store, mutate: bool):
    T = store.types
    Time = T["builtin_interfaces/msg/Time"]
    Inner = T["airoxr_test_msgs/msg/Inner"]
    all_types = T["airoxr_test_msgs/msg/AllTypes"](
        # rosbags packs `byte` as signed int8; -85 is the same wire byte as 0xAB.
        flag=True, b=-85, c=0x41, i8=-5, u8=200, i16=-1234, u16=54321,
        i32=-123456789, u32=3000000000, i64=-1234567890123,
        u64=12345678901234567890, f32=1.5, f64=-2.25,
        text="hello, robot", short_text="eight ch",
        fixed_bytes=np.array([1, 2, 3], dtype=np.uint8),
        fixed_doubles=np.array([0.5, -0.125], dtype=np.float64),
        fixed_strings=["", "two"],
        numbers=np.array([-1, 0, 1, 2147483647], dtype=np.int32),
        bounded_numbers=np.array([7, -7], dtype=np.int16),
        flags=np.array([True, False, True], dtype=np.bool_),
        words=["alpha", "", "gamma"],
        short_words=["ab", "cde"],
        inner=Inner(id=9, value=6.5, label="in"),
        inners=[Inner(id=1, value=1.0, label="a"), Inner(id=2, value=2.0, label="")],
        inner_pair=[Inner(id=3, value=3.0, label="x"), Inner(id=4, value=-4.0, label="yz")],
        stamp=Time(sec=-5, nanosec=999999999),
        last=0x7F if not mutate else 0x7E,
    )
    action_record = T["airoxr_msgs/msg/ActionRecord"](
        sequence=42, stamp=Time(sec=1765000000, nanosec=123456789),
        node="wheel_controller", action="MotorEnable", target="axis/0",
        action_class=1, origin=2, decision=2, reason="not-armed",
        prev_hash=np.arange(32, dtype=np.uint8),
        hash=np.array([255 - i for i in range(32)], dtype=np.uint8),
    )
    return {
        "all_types": (all_types, "airoxr_test_msgs/msg/AllTypes"),
        "action_record": (action_record, "airoxr_msgs/msg/ActionRecord"),
    }


def run(golden: str, *args: str) -> subprocess.CompletedProcess:
    return subprocess.run([golden, *args], capture_output=True, text=True, check=False)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--golden", required=True)
    ap.add_argument("--mutate", action="store_true")
    args = ap.parse_args()

    store = make_store()
    lyrical, standard = lyrical_samples()
    cases = [(store, key, msg, typename)
             for key, (msg, typename) in samples(store, args.mutate).items()]
    cases += [(lyrical, key, msg, typename) for key, (msg, typename) in standard.items()]
    failed = False
    for store, key, msg, typename in cases:
        reference = bytes(store.serialize_cdr(msg, typename, little_endian=True)).hex()
        enc = run(args.golden, "encode", key)
        ours = enc.stdout.strip()
        if enc.returncode != 0:
            print(f"{key}: msg_golden encode failed: {enc.stderr.strip()}")
            failed = True
        elif ours != reference:
            print(f"{key}: bytes differ from rosbags")
            print(f"  rosbags: {reference}")
            print(f"  airoxr : {ours}")
            first = next((i for i, (a, b) in enumerate(zip(reference, ours)) if a != b),
                         min(len(reference), len(ours)))
            print(f"  first difference at byte {first // 2}")
            failed = True
        else:
            print(f"{key}: {len(reference) // 2} bytes identical to rosbags")
        dec = run(args.golden, "check", key, reference)
        if dec.returncode != 0:
            print(f"{key}: decoding rosbags' bytes failed: {dec.stderr.strip()}")
            failed = True
        else:
            print(f"{key}: rosbags' bytes decode to the sample")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
