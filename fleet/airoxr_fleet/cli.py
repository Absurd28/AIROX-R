# SPDX-License-Identifier: Apache-2.0
"""airoxr-fleet: releases, staged rollouts, fleet status, and the fleet log.

  airoxr-fleet release init --keys DIR --repo DIR
  airoxr-fleet release add --keys DIR --repo DIR --version V --image KIND=PATH ...
                           [--timestamp-expired]
  airoxr-fleet rollout VERSION --fleet fleet.toml --repo DIR --trusted-root ROOT.json
                       --state DIR --log FILE
  airoxr-fleet status --fleet fleet.toml
  airoxr-fleet log verify FILE

"release init" makes the keys (in --keys, which must not exist yet) and an
empty repository, and prints the root metadata to give the fleet server.
"rollout" verifies the release against that root first; exit 0 when every
robot has the version, 3 when the rollout halted, 4 when the release was
refused. "--timestamp-expired" makes a release whose timestamp has already
expired (for the checks).
"""
from __future__ import annotations

import argparse
import sys
from datetime import datetime, timedelta, timezone
from pathlib import Path

from . import config as fleet_config
from . import release
from .fleetlog import FleetLog, verify
from .robots import BusRobot
from .rollout import ConfirmerApprover, rollout


def _bus(locator: str):
    from airar.bus import Bus  # eclipse-zenoh and rosbags, only when the bus is used

    return Bus(locator)


def cmd_release(args) -> int:
    keys, repo = Path(args.keys), Path(args.repo)
    try:
        if args.action == "init":
            signers = release.make_keys(keys)
            root = release.init_repo(repo, signers)
            print(f"airoxr-fleet: keys in {keys}; repository in {repo}")
            print(f"airoxr-fleet: give the fleet server this root: {root}")
            return 0
        images = {}
        for spec in args.image or []:
            kind, sep, path = spec.partition("=")
            if not sep:
                print(f"airoxr-fleet: --image wants KIND=PATH, not {spec}", file=sys.stderr)
                return 2
            images[kind] = Path(path)
        if not images:
            print("airoxr-fleet: a release needs at least one --image", file=sys.stderr)
            return 2
        expires = (datetime.now(timezone.utc) - timedelta(hours=1)
                   if args.timestamp_expired else None)
        release.add_release(repo, release.load_keys(keys), args.version, images, expires)
        print(f"airoxr-fleet: released {args.version}: {', '.join(sorted(images))}")
        return 0
    except release.ReleaseError as e:
        print(f"airoxr-fleet: {e}", file=sys.stderr)
        return 4


def cmd_rollout(args) -> int:
    try:
        cfg = fleet_config.load(Path(args.fleet))
    except fleet_config.ConfigError as e:
        print(f"airoxr-fleet: {e}", file=sys.stderr)
        return 2
    log = FleetLog(Path(args.log), echo=lambda s: print(s, flush=True))
    kinds = tuple(sorted({r.kind for r in cfg.robots}))
    try:
        images = release.verify_release(Path(args.repo), Path(args.trusted_root),
                                        Path(args.state), args.version, kinds)
    except release.ReleaseError as e:
        log.append("release/refused", version=args.version, why=str(e)[:200])
        print(f"airoxr-fleet: release {args.version} refused: {e}", flush=True)
        return 4
    log.append("release/verified", version=args.version,
               images={k: {"sha256": v.sha256, "length": v.length} for k, v in images.items()})
    buses = []
    try:
        fleet_bus = _bus(cfg.router)
        buses.append(fleet_bus)
        approver = ConfirmerApprover(fleet_bus, cfg.policy.approval_s)
        robots = []
        for rc in cfg.robots:
            bus = _bus(rc.locator)
            buses.append(bus)
            robots.append((BusRobot(rc, bus), rc.stage, rc.kind))
        result = rollout(args.version, images, robots, approver, log, cfg.policy,
                         say=lambda s: print(s, flush=True))
    finally:
        for b in buses:
            b.close()
    for r in result.robots:
        extra = f" ({r.why})" if r.why else ""
        print(f"airoxr-fleet: {r.name} (stage {r.stage}): {r.result} {r.old}->{r.new}{extra}")
    print(f"airoxr-fleet: rollout {args.version} {result.status}"
          + (f": {result.why}" if result.why else ""), flush=True)
    return 0 if result.status == "done" else 3


def cmd_status(args) -> int:
    try:
        cfg = fleet_config.load(Path(args.fleet))
    except fleet_config.ConfigError as e:
        print(f"airoxr-fleet: {e}", file=sys.stderr)
        return 2
    rc_ = 0
    for rc in cfg.robots:
        bus = _bus(rc.locator)
        try:
            robot = BusRobot(rc, bus)
            s = robot.current(args.timeout)
            health = robot.soak(s.version, 2.0) if s else None
        finally:
            bus.close()
        if s is None:
            print(f"{rc.name}: no answer (stage {rc.stage}, {rc.kind})")
            rc_ = 1
            continue
        h = "healthy" if health and health.ok else f"unhealthy ({health.why})"
        print(f"{rc.name}: version={s.version} confirmed={'yes' if s.confirmed else 'no'} "
              f"state={s.state} {h} (stage {rc.stage}, {rc.kind})")
    return rc_


def cmd_log(args) -> int:
    check = verify(Path(args.file))
    if check.ok:
        print(f"airoxr-fleet: {args.file}: {check.entries} entries, chain intact")
        return 0
    print(f"airoxr-fleet: {args.file}: BROKEN at line {check.bad_line} ({check.why}); "
          f"{check.entries} entries before it are intact")
    return 1


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(prog="airoxr-fleet", description=__doc__.split("\n\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("release")
    r.add_argument("action", choices=("init", "add"))
    r.add_argument("--keys", required=True)
    r.add_argument("--repo", required=True)
    r.add_argument("--version")
    r.add_argument("--image", action="append")
    r.add_argument("--timestamp-expired", action="store_true")
    ro = sub.add_parser("rollout")
    ro.add_argument("version")
    ro.add_argument("--fleet", required=True)
    ro.add_argument("--repo", required=True)
    ro.add_argument("--trusted-root", required=True)
    ro.add_argument("--state", required=True)
    ro.add_argument("--log", required=True)
    st = sub.add_parser("status")
    st.add_argument("--fleet", required=True)
    st.add_argument("--timeout", type=float, default=5.0)
    lg = sub.add_parser("log")
    lg.add_argument("action", choices=("verify",))
    lg.add_argument("file")
    args = p.parse_args(argv)
    if args.cmd == "release":
        if args.action == "add" and not args.version:
            p.error("release add needs --version")
        return cmd_release(args)
    if args.cmd == "rollout":
        return cmd_rollout(args)
    if args.cmd == "status":
        return cmd_status(args)
    return cmd_log(args)
