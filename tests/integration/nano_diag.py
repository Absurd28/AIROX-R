#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Watch Nano Lite's /diagnostics on the bus and check it.

Subscribes to the rmw_zenoh key of /diagnostics (ROS domain 0), decodes each
sample as diagnostic_msgs/msg/DiagnosticArray with rosbags' ROS 2 Lyrical
types (independently of our generated code), and prints one line per sample:

  diag: <seconds since start> level=<n> hw=<id> key=value ...

Then it checks what was asked and exits 0 if everything holds:

  --count N          at least N samples arrived (default 1)
  --within S         ... within S seconds of the first one (default: no limit)
  --max-gap S        no gap between samples longer than S seconds
  --expect KEY=VAL   the last sample has this value (repeatable)
  --hardware-id ID   only samples from this hardware id count

  nano_diag.py --connect tcp/127.0.0.1:7447 --timeout 15 --count 10 --within 12
"""
from __future__ import annotations

import argparse
import sys
import threading
import time

import zenoh
from rosbags.typesys import Stores, get_typestore

TYPE = "diagnostic_msgs/msg/DiagnosticArray"


def open_session(connect: str):
    conf = zenoh.Config()
    conf.insert_json5("mode", '"client"')
    conf.insert_json5("connect/endpoints", f'["{connect}"]')
    conf.insert_json5("scouting/multicast/enabled", "false")
    return zenoh.open(conf)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--connect", required=True)
    ap.add_argument("--timeout", type=float, default=10.0, help="give up after this many seconds")
    ap.add_argument("--count", type=int, default=1)
    ap.add_argument("--within", type=float, default=None)
    ap.add_argument("--max-gap", type=float, default=None)
    ap.add_argument("--expect", action="append", default=[], metavar="KEY=VAL")
    ap.add_argument("--hardware-id", default=None)
    ap.add_argument("--quiet", action="store_true", help="print only the summary")
    args = ap.parse_args()

    store = get_typestore(Stores.ROS2_LYRICAL)
    lock = threading.Lock()
    times: list[float] = []
    last: dict[str, str] = {}
    errors: list[str] = []
    done = threading.Event()
    t0 = time.monotonic()

    def on_sample(sample) -> None:
        try:
            msg = store.deserialize_cdr(sample.payload.to_bytes(), TYPE)
        except Exception as e:  # a sample that is not a DiagnosticArray
            with lock:
                errors.append(f"undecodable sample on {sample.key_expr}: {e}")
            return
        if len(msg.status) != 1:
            return
        status = msg.status[0]
        if args.hardware_id is not None and status.hardware_id != args.hardware_id:
            return
        values = {kv.key: kv.value for kv in status.values}
        now = time.monotonic() - t0
        with lock:
            times.append(now)
            last.clear()
            last.update(values)
            if not args.quiet:
                pairs = " ".join(f"{k}={v}" for k, v in values.items())
                print(f"diag: {now:6.2f} level={status.level} hw={status.hardware_id} {pairs}",
                      flush=True)
            if len(times) >= args.count and not args.expect:
                done.set()

    session = open_session(args.connect)
    sub = session.declare_subscriber("0/diagnostics/**", on_sample)
    done.wait(args.timeout)
    sub.undeclare()
    session.close()

    with lock:
        failures = list(errors)
        if len(times) < args.count:
            failures.append(f"{len(times)} samples, wanted {args.count}")
        if args.within is not None and len(times) >= args.count:
            span = times[args.count - 1] - times[0]
            if span > args.within:
                failures.append(f"{args.count} samples took {span:.2f} s, more than {args.within}")
        if args.max_gap is not None and len(times) >= 2:
            gap = max(b - a for a, b in zip(times, times[1:]))
            if gap > args.max_gap:
                failures.append(f"largest gap {gap:.2f} s, more than {args.max_gap}")
        for item in args.expect:
            key, _, want = item.partition("=")
            if last.get(key) != want:
                failures.append(f"{key}={last.get(key)!r}, wanted {want!r}")
        gaps = [b - a for a, b in zip(times, times[1:])]
        summary = f"{len(times)} samples"
        if gaps:
            summary += f", gaps {min(gaps):.2f}..{max(gaps):.2f} s"
    for f in failures:
        print(f"nano_diag: FAIL: {f}", file=sys.stderr)
    print(f"nano_diag: {summary}: {'FAIL' if failures else 'OK'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
