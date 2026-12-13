# SPDX-License-Identifier: Apache-2.0
"""fleet.toml: the fleet's robots, its own router, and the rollout's timings.

    [server]
    router = "tcp/127.0.0.1:7500"     # where the operator's confirmer listens

    [rollout]                          # all optional
    soak_s = 20
    confirm_s = 240
    approval_s = 60

    [[robot]]
    name = "rover-linux"
    kind = "linux"                     # which image of a release: linux or nano
    locator = "tcp/127.0.0.1:7461"     # the robot's own router
    stage = 1                          # 1 is the canary
"""
from __future__ import annotations

import tomllib
from dataclasses import dataclass
from pathlib import Path

from .release import KINDS
from .robots import RobotConfig
from .rollout import Policy


class ConfigError(Exception):
    pass


@dataclass
class FleetConfig:
    router: str
    robots: list[RobotConfig]
    policy: Policy


def load(path: Path) -> FleetConfig:
    try:
        data = tomllib.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, tomllib.TOMLDecodeError) as e:
        raise ConfigError(f"{path}: {e}") from e
    router = data.get("server", {}).get("router")
    if not isinstance(router, str) or not router:
        raise ConfigError(f"{path}: [server] router is missing")
    robots = []
    names = set()
    for i, r in enumerate(data.get("robot", []), 1):
        try:
            rc = RobotConfig(str(r["name"]), str(r["kind"]), str(r["locator"]), int(r["stage"]))
        except (KeyError, TypeError, ValueError) as e:
            raise ConfigError(f"{path}: robot {i}: needs name, kind, locator and stage ({e})") from e
        if rc.kind not in KINDS:
            raise ConfigError(f"{path}: robot {rc.name}: kind must be one of {', '.join(KINDS)}")
        if rc.name in names:
            raise ConfigError(f"{path}: robot {rc.name} is listed twice")
        if rc.stage < 1:
            raise ConfigError(f"{path}: robot {rc.name}: stage must be 1 or more")
        names.add(rc.name)
        robots.append(rc)
    if not robots:
        raise ConfigError(f"{path}: no [[robot]]")
    ro = data.get("rollout", {})
    policy = Policy(soak_s=float(ro.get("soak_s", 20)), confirm_s=float(ro.get("confirm_s", 240)),
                    approval_s=float(ro.get("approval_s", 60)))
    return FleetConfig(router, robots, policy)
