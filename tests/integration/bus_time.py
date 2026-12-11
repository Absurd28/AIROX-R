#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Publish the host's wall clock on the bus, for nodes with no IP link.

A builtin_interfaces/msg/Time (CDR, little endian) on the key airoxr/time,
twice a second. base_controller's Zephyr build with
CONFIG_AIROXR_BASE_BUS_TIME sets its clock from the first sample, so signed
tokens can be checked for expiry. For the integration checks only: like
SNTP, nothing authenticates it.

    bus_time.py --connect tcp/127.0.0.1:7447
"""

import argparse
import struct
import time

KEY = "airoxr/time"
CDR_LE = b"\x00\x01\x00\x00"  # CDR encapsulation header, little endian


def encode(now_ns: int) -> bytes:
    sec, nanosec = divmod(now_ns, 1_000_000_000)
    return CDR_LE + struct.pack("<iI", sec, nanosec)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--connect", required=True, help="router locator")
    parser.add_argument("--period", type=float, default=0.5, help="seconds between samples")
    args = parser.parse_args()

    import zenoh  # imported here so encode() can be tested without it

    conf = zenoh.Config()
    conf.insert_json5("mode", '"client"')
    conf.insert_json5("connect/endpoints", f'["{args.connect}"]')
    conf.insert_json5("scouting/multicast/enabled", "false")
    with zenoh.open(conf) as session:
        pub = session.declare_publisher(KEY)
        print(f"bus_time: publishing on {KEY} via {args.connect}", flush=True)
        while True:
            pub.put(encode(time.time_ns()))
            time.sleep(args.period)


if __name__ == "__main__":
    main()
