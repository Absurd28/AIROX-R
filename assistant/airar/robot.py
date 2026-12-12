# SPDX-License-Identifier: Apache-2.0
"""The robot as AIRA-R sees it: Core's topics, read and written through the bus.

AIRA-R never drives the wheels. It sends goals to the navigator (/nav/goal), asks the operator's
confirmer for a signed arming token (/confirm/request), and passes that token to the base
(/base/arm). The base and the navigator enforce their own limits whatever AIRA-R asks.

Readings older than their limit are refused (grounding layer 8): a stale pose is not a pose.
"""
from __future__ import annotations

import itertools
import math
import os
import secrets
import threading
import time
import tomllib
from dataclasses import dataclass
from pathlib import Path

from . import guard
from .bus import REPO, Bus

ORIGIN_ASSISTANT = 2  # ActionRecord::ORIGIN_ASSISTANT
GOTO, MOVE, TURN = 0, 1, 2  # NavGoal kinds
NAV_STATES = {0: "idle", 1: "driving", 2: "arrived", 3: "failed", 4: "cancelled"}
TERMINAL = {"arrived", "failed", "cancelled"}

# How long to wait for the navigator's first answer to a goal, resending the goal (same id; the
# navigator decides each id once) every RESEND_S in case one message was lost on the way.
ANSWER_S = 10.0
RESEND_S = 1.0

# How old a reading may be before it counts as missing (seconds).
STALE_S = {"/odom": 1.0, "/base/state": 3.0, "/imu": 1.0, "/joint_states": 1.0, "/nav/status": 3.0}

SENSORS = {"imu": "/imu", "odometry": "/odom", "wheel encoders": "/joint_states"}


class RobotError(RuntimeError):
    """Something the robot did not do, or a reading AIRA-R cannot trust. Reported, never filled in."""


@dataclass
class Place:
    name: str
    x: float
    y: float
    note: str = ""


def default_places_path() -> Path:
    env = os.environ.get("AIROXR_PLACES")
    if env:
        return Path(env)
    system = Path("/etc/airoxr/places.toml")
    return system if system.exists() else REPO / "edge" / "etc" / "places.toml"


def load_places(path: Path) -> dict[str, Place]:
    data = tomllib.loads(path.read_text(encoding="utf-8"))
    out = {}
    for name, p in data.get("places", {}).items():
        out[name.lower()] = Place(name.lower(), float(p["x"]), float(p["y"]), str(p.get("note", "")))
    return out


def yaw_of(q) -> float:
    return math.atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z))


class Robot:
    def __init__(self, bus: Bus, places: dict[str, Place], *, confirm_timeout_s: float = 45.0,
                 sleep=time.sleep):
        self.bus = bus
        self.places = places
        self.confirm_timeout_s = confirm_timeout_s
        self.sleep = sleep
        self._ids = itertools.count(1)
        self._session = secrets.token_hex(3)
        self.cancelled = threading.Event()
        bus.subscribe("/odom", "nav_msgs/msg/Odometry")
        bus.subscribe("/base/state", "airoxr_msgs/msg/BaseState")
        bus.subscribe("/nav/status", "airoxr_msgs/msg/NavStatus")
        bus.subscribe("/imu", "sensor_msgs/msg/Imu")
        bus.subscribe("/joint_states", "sensor_msgs/msg/JointState")
        bus.subscribe("/confirm/reply", "airoxr_msgs/msg/ConfirmReply")

    def _new_id(self, prefix: str) -> str:
        return f"{prefix}-{self._session}-{next(self._ids)}"

    # ---------------- readings ----------------
    def _fresh(self, topic: str, what: str):
        s = self.bus.latest(topic)
        if s is None:
            raise RobotError(f"there is no {what} ({topic}) from the robot")
        if guard.on(8) and s.age_s > STALE_S[topic]:
            raise RobotError(f"the {what} ({topic}) is {s.age_s:.1f} s old, so I can't trust it")
        return s.msg, s.age_s

    def state(self) -> dict:
        m, age = self._fresh("/base/state", "base state")
        return {"armed": bool(m.armed), "devices_ready": bool(m.devices_ready),
                "max_speed_m_s": round(float(m.max_linear), 3),
                "max_turn_rate_rad_s": round(float(m.max_angular), 3),
                "last_event": m.last_event or "none", "age_s": round(age, 2)}

    def pose(self) -> dict:
        m, age = self._fresh("/odom", "odometry")
        p = m.pose.pose
        return {"x_m": round(float(p.position.x), 3), "y_m": round(float(p.position.y), 3),
                "heading_deg": round(math.degrees(yaw_of(p.orientation)), 1),
                "speed_m_s": round(float(m.twist.twist.linear.x), 3),
                "turn_rate_rad_s": round(float(m.twist.twist.angular.z), 3),
                "frame": m.header.frame_id or "odom", "age_s": round(age, 2)}

    def nav(self) -> dict | None:
        s = self.bus.latest("/nav/status")
        if s is None:
            return None
        m = s.msg
        return {"id": m.id, "label": m.label, "state": NAV_STATES.get(int(m.state), "unknown"),
                "remaining_m": round(float(m.remaining), 3), "reason": m.reason, "age_s": round(s.age_s, 2)}

    def joint_names(self) -> list[str]:
        s = self.bus.latest("/joint_states")
        return list(s.msg.name) if s is not None else []

    def sensor_names(self) -> list[str]:
        """Sensors that have published at all (a fresh check comes on reading)."""
        names = [n for n, topic in SENSORS.items() if self.bus.latest(topic) is not None]
        return names + self.joint_names()

    def read_sensor(self, name: str) -> dict:
        key = name.lower()
        if key == "imu":
            m, age = self._fresh("/imu", "IMU reading")
            return {"sensor": "imu", "turn_rate_rad_s": round(float(m.angular_velocity.z), 4),
                    "accel_x_m_s2": round(float(m.linear_acceleration.x), 3),
                    "accel_z_m_s2": round(float(m.linear_acceleration.z), 3), "age_s": round(age, 2)}
        if key == "odometry":
            return {"sensor": "odometry", **self.pose()}
        m, age = self._fresh("/joint_states", "wheel encoder reading")
        names = list(m.name)
        if key == "wheel encoders":
            return {"sensor": "wheel encoders", "age_s": round(age, 2), "wheels": [
                {"name": n, "position_rad": round(float(m.position[i]), 3),
                 "velocity_rad_s": round(float(m.velocity[i]), 3)} for i, n in enumerate(names)]}
        if key in names:
            i = names.index(key)
            return {"sensor": key, "position_rad": round(float(m.position[i]), 3),
                    "velocity_rad_s": round(float(m.velocity[i]), 3), "age_s": round(age, 2)}
        raise RobotError(f"there is no sensor called {name!r}")

    # ---------------- actions ----------------
    def go(self, kind: int, *, x: float = 0.0, y: float = 0.0, distance: float = 0.0,
           angle: float = 0.0, speed: float = 0.0, label: str = "", timeout_s: float = 120.0) -> dict:
        """Send one goal to the navigator and wait for its outcome."""
        self.cancelled.clear()
        gid = self._new_id("aira")
        goal = self.bus.make("airoxr_msgs/msg/NavGoal", id=gid, kind=kind, x=float(x), y=float(y),
                             distance=float(distance), angle=float(angle), speed=float(speed),
                             origin=ORIGIN_ASSISTANT, label=label[:32])
        first = None
        for _ in range(int(ANSWER_S / RESEND_S)):
            self.bus.publish("/nav/goal", "airoxr_msgs/msg/NavGoal", goal)
            first = self.bus.wait_for("/nav/status", lambda m: m.id == gid, RESEND_S, sleep=self.sleep)
            if first is not None:
                break
        if first is None:
            raise RobotError("the navigator did not answer (is airoxr-navigator running?)")
        clock = self.bus.clock
        end = clock() + timeout_s
        while True:
            s = self.bus.latest("/nav/status")
            if s is not None and s.msg.id == gid:
                state = NAV_STATES.get(int(s.msg.state), "unknown")
                if state in TERMINAL:
                    return {"goal": gid, "state": state, "reason": s.msg.reason,
                            "remaining_m": round(float(s.msg.remaining), 3)}
                if s.age_s > STALE_S["/nav/status"]:
                    raise RobotError("lost contact with the navigator during the goal")
            elif s is not None and s.msg.id != gid:
                return {"goal": gid, "state": "replaced", "reason": f"another goal ({s.msg.id}) took over",
                        "remaining_m": None}
            if clock() >= end:
                self.cancel()
                raise RobotError(f"the goal did not finish within {timeout_s:.0f} s, so I cancelled it")
            self.sleep(0.05)

    def cancel(self) -> dict:
        """Cancel any goal. Never blocked, needs no model."""
        self.cancelled.set()
        self.bus.publish("/nav/cancel", "std_msgs/msg/String",
                         self.bus.make("std_msgs/msg/String", data="cancel"))
        return {"cancel_sent": True}

    def arm(self, summary: str) -> dict:
        """Ask the operator's confirmer for a signed token, then pass it to the base."""
        rid = self._new_id("arm")
        req = self.bus.make("airoxr_msgs/msg/ConfirmRequest", id=rid, action="base/arm", target="base",
                            summary=summary[:160], origin=ORIGIN_ASSISTANT)
        self.bus.publish("/confirm/request", "airoxr_msgs/msg/ConfirmRequest", req)
        reply = self.bus.wait_for("/confirm/reply", lambda m: m.id == rid, self.confirm_timeout_s,
                                  sleep=self.sleep)
        if reply is None:
            raise RobotError("no answer from the operator's confirmer (is airoxr-confirm running?)")
        if not reply.approved:
            raise RobotError(f"the operator did not approve arming ({reply.reason})")
        self.bus.publish("/base/arm", "airoxr_msgs/msg/ArmRequest",
                         self.bus.make("airoxr_msgs/msg/ArmRequest", arm=True,
                                       confirmation=reply.confirmation))
        return {"arm_request_sent": True, "operator": "approved"}

    def disarm(self) -> dict:
        """Disarm the base. Never blocked."""
        self.bus.publish("/base/arm", "airoxr_msgs/msg/ArmRequest",
                         self.bus.make("airoxr_msgs/msg/ArmRequest", arm=False))
        return {"disarm_sent": True}

    def wait_state(self, predicate, timeout_s: float = 2.0) -> dict | None:
        """The base state once predicate(state dict) holds, or None."""
        end = self.bus.clock() + timeout_s
        while True:
            try:
                st = self.state()
                if predicate(st):
                    return st
            except RobotError:
                pass
            if self.bus.clock() >= end:
                return None
            self.sleep(0.05)
