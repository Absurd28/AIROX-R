# SPDX-License-Identifier: Apache-2.0
"""A staged rollout: canary first, one stage at a time, halted at the first failure.

For each robot, in stage order:
  1. Its current version, from its update node (no answer: halt; nothing is assumed).
  2. Already on the release's version and confirmed: nothing to install.
  3. The operator's approval: the confirmer signs a one-time token for
     update/install on exactly this image's SHA-256. No token: halt (and the
     robot would refuse anyway: it checks the token itself).
  4. The install over the bus. Refused or failed: halt.
  5. The outcome after the restart: the new version confirmed (its own
     self-test passed), or the old one back (rolled back), or neither in time.
     Anything but confirmed: halt.
  6. The soak: healthy for soak_s seconds (robots.BusRobot.soak). Not: halt.
A halted rollout starts no later robot and no later stage. Robots already
updated keep the new version: the server never downgrades on its own.
Every step goes to the fleet log.
"""
from __future__ import annotations

import secrets
from dataclasses import dataclass, field
from typing import Callable, Protocol

from .fleetlog import FleetLog
from .release import Image

ORIGIN_OPERATOR = 1


@dataclass
class Policy:
    soak_s: float = 20.0
    confirm_s: float = 240.0      # restart, self-test and confirm
    approval_s: float = 60.0
    status_s: float = 10.0


@dataclass
class RobotResult:
    name: str
    stage: int
    result: str                   # updated, already, halted, not-reached
    why: str = ""
    old: str = ""
    new: str = ""


@dataclass
class RolloutResult:
    version: str
    status: str                   # done or halted
    why: str = ""
    robots: list[RobotResult] = field(default_factory=list)


class Approver(Protocol):
    def approve(self, robot: str, image: Image, stage: int) -> tuple[object | None, str]:
        """(SignedConfirmation message or None, reason)."""


class ConfirmerApprover:
    """Asks the operator's confirmer (scripts/airoxr-confirm.py) on the fleet's
    own router: /confirm/request and /confirm/reply."""

    def __init__(self, bus, timeout_s: float = 60.0):
        self.bus = bus
        self.timeout_s = timeout_s
        bus.subscribe("/confirm/reply", "airoxr_msgs/msg/ConfirmReply")

    def approve(self, robot: str, image: Image, stage: int):
        rid = f"fleet-{secrets.token_hex(6)}"
        summary = (f"Fleet rollout: install {image.kind} firmware {image.version} on {robot} "
                   f"(stage {stage})")[:160]
        req = self.bus.make("airoxr_msgs/msg/ConfirmRequest", id=rid, action="update/install",
                            target=image.sha256, summary=summary, origin=ORIGIN_OPERATOR)
        self.bus.publish("/confirm/request", "airoxr_msgs/msg/ConfirmRequest", req)
        reply = self.bus.wait_for("/confirm/reply", lambda m: m.id == rid, self.timeout_s)
        if reply is None:
            return None, "no-answer"
        if not reply.approved:
            return None, reply.reason or "declined"
        token = reply.confirmation.token
        if token.action != "update/install" or token.target != image.sha256:
            return None, "token-for-something-else"
        return reply.confirmation, "approved"


class Robot(Protocol):
    name: str

    def current(self, timeout_s: float = 5.0): ...
    def install(self, image: Image, confirmation): ...
    def outcome(self, old: str, new: str, after: int, timeout_s: float): ...
    def soak(self, version: str, seconds: float): ...


def stages(robots: list[tuple[object, int]]) -> list[tuple[int, list]]:
    """[(stage, [robots...]), ...] in stage order; robots keep their listed order."""
    out: dict[int, list] = {}
    for robot, stage in robots:
        out.setdefault(stage, []).append(robot)
    return sorted(out.items())


def rollout(version: str, images: dict[str, Image], robots: list[tuple[Robot, int, str]],
            approver: Approver, log: FleetLog, policy: Policy = Policy(),
            say: Callable[[str], None] = print) -> RolloutResult:
    """robots: (robot, stage, kind). images: the verified release, by kind."""
    result = RolloutResult(version, "done")
    plan = stages([((r, kind), stage) for r, stage, kind in robots])
    log.append("rollout/start", version=version,
               stages=[[r.name for r, _ in group] for _, group in plan])
    halted_why = ""
    for stage, group in plan:
        if halted_why:
            for robot, _ in group:
                result.robots.append(RobotResult(robot.name, stage, "not-reached", halted_why))
            continue
        for robot, kind in group:
            if halted_why:
                result.robots.append(RobotResult(robot.name, stage, "not-reached", halted_why))
                continue
            r = _one(robot, stage, images[kind], approver, log, policy, say)
            result.robots.append(r)
            if r.result == "halted":
                halted_why = f"{robot.name}: {r.why}"
        if not halted_why:
            log.append("stage/done", stage=stage)
    if halted_why:
        result.status, result.why = "halted", halted_why
        log.append("rollout/halted", version=version, why=halted_why)
    else:
        log.append("rollout/done", version=version)
    return result


def _one(robot: Robot, stage: int, image: Image, approver: Approver, log: FleetLog,
         policy: Policy, say: Callable[[str], None]) -> RobotResult:
    name = robot.name
    r = RobotResult(name, stage, "halted", new=image.version)
    before = robot.current(policy.status_s)
    if before is None:
        r.why = "no /update/status"
        log.append("robot/unreachable", name)
        return r
    r.old = before.version
    if before.version == image.version and before.confirmed:
        r.result = "already"
        log.append("robot/already", name, version=image.version)
        return r
    log.append("approval/asked", name, sha256=image.sha256, version=image.version)
    say(f"airoxr-fleet: {name}: asking the operator to approve {image.kind} {image.version}")
    confirmation, why = approver.approve(name, image, stage)
    log.append("approval/answer", name, approved=confirmation is not None, reason=why)
    if confirmation is None:
        r.why = f"approval: {why}"
        return r
    say(f"airoxr-fleet: {name}: installing {image.version} ({image.length} bytes) over {before.version}")
    inst = robot.install(image, confirmation)
    log.append("install/sent", name, ok=inst.ok, why=inst.why, seconds=round(inst.seconds, 1),
               resends=inst.resends)
    if not inst.ok:
        r.why = f"install: {inst.why}"
        return r
    say(f"airoxr-fleet: {name}: sent in {inst.seconds:.1f} s; waiting for it to restart and confirm")
    out = robot.outcome(before.version, image.version, inst.after, policy.confirm_s)
    log.append("robot/outcome", name, result=out.result, version=out.version,
               seconds=round(out.seconds, 1))
    if out.result != "confirmed":
        r.why = f"{out.result} (running {out.version or 'unknown'})"
        return r
    say(f"airoxr-fleet: {name}: {image.version} confirmed; soaking {policy.soak_s:.0f} s")
    health = robot.soak(image.version, policy.soak_s)
    log.append("health/soak", name, ok=health.ok, why=health.why, samples=health.samples,
               events=health.events)
    if not health.ok:
        r.why = f"health: {health.why}"
        return r
    r.result = "updated"
    return r

