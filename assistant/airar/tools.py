# SPDX-License-Identifier: Apache-2.0
# Tool and Registry adapted from AIRUX's aira/tools/base.py (MIT, Copyright 2026 Aryan Mitra).
"""The robot agent's eight tools, and what the broker and guard need to know about each.

Risk is computed in code:
  READ      runs freely               robot_status, where_am_i, list_places, sensors
  MOTION    needs your yes in the CLI go_to, move
  OPERATOR  needs the operator's signed token (asked for by the tool itself)   arm
  SAFE      never blocked, never sampled                                       stop, disarm
"""
from __future__ import annotations

import enum
import math
from dataclasses import dataclass, field
from typing import Any, Callable

from .robot import GOTO, MOVE, TURN, Robot, RobotError

MAX_GOAL_M = 20.0        # the navigator's own limit (Config::max_goal_m)
MAX_TURN_DEG = 720.0
ARRIVE_TOLERANCE_M = 0.25
MOVE_TOLERANCE_M = 0.10
TURN_TOLERANCE_DEG = 10.0
NOT_ARMED = "the base is not armed, so it cannot move; it needs arming first (arm)"


class Risk(enum.Enum):
    READ = "read"
    MOTION = "motion"
    OPERATOR = "operator"
    SAFE = "safe"


CONFIRM = {Risk.MOTION}                  # the broker asks you
SAMPLED = {Risk.MOTION, Risk.OPERATOR}   # the agent samples the call 3 times (layer 5)


class ToolError(RuntimeError):
    pass


@dataclass
class ToolResult:
    ok: bool
    data: Any = None
    error: str = ""

    def to_dict(self) -> dict:
        return {"ok": self.ok, "data": self.data} if self.ok else {"ok": False, "error": self.error}


@dataclass
class Tool:
    name: str
    description: str
    params: dict
    required: list[str]
    handler: Callable[..., Any]
    risk: Callable[[dict], Risk] | Risk = Risk.READ
    # layer 2: (kind, value, exists, known names) for everything the call names
    entities: Callable[[dict], list[tuple[str, str, bool, list[str]]]] | None = None
    # the envelope, checked by the broker before anything is asked or sent: a reason, or None
    limits: Callable[[dict], str | None] | None = None
    # layer 6: after a successful call, read the new state back -> (verified, detail)
    readback: Callable[[dict, Any], tuple[bool, str]] | None = None
    changes_state: bool = False

    def normalise(self, args: dict) -> dict:
        """Drop optional numbers given as 0: small models fill every field, and a zero
        distance, angle or speed means "not given" (the navigator's default speed)."""
        return {k: v for k, v in args.items()
                if not (k not in self.required and self.params.get(k, {}).get("type") == "number"
                        and not isinstance(v, bool) and v == 0)}

    def risk_of(self, args: dict) -> Risk:
        return self.risk(args) if callable(self.risk) else self.risk

    def args_schema(self) -> dict:
        return {"type": "object", "properties": self.params, "required": self.required,
                "additionalProperties": False}

    def signature(self) -> str:
        ps = ", ".join(f"{k}{'' if k in self.required else '?'}" for k in self.params)
        return f"{self.name}({ps}): {self.description}"


@dataclass
class Registry:
    tools: dict[str, Tool] = field(default_factory=dict)
    cap: int = 8

    def add(self, tool: Tool) -> Tool:
        if tool.name in self.tools:
            raise ValueError(f"duplicate tool {tool.name}")
        if len(self.tools) >= self.cap:
            raise ValueError(f"the robot agent already has {self.cap} tools")
        self.tools[tool.name] = tool
        return tool

    def get(self, name: str) -> Tool | None:
        return self.tools.get(name)

    def all(self) -> list[Tool]:
        return list(self.tools.values())


def S(desc: str, **extra) -> dict:
    return {"type": "string", "description": desc, **extra}


def N(desc: str, **extra) -> dict:
    return {"type": "number", "description": desc, **extra}


def _call(fn, *a, **kw):
    try:
        return fn(*a, **kw)
    except RobotError as exc:
        raise ToolError(str(exc)) from exc


def build(robot: Robot) -> Registry:
    reg = Registry()

    def place_names() -> list[str]:
        return sorted(robot.places)

    def nearest(x: float, y: float) -> tuple[str, float] | None:
        if not robot.places:
            return None
        p = min(robot.places.values(), key=lambda p: math.hypot(p.x - x, p.y - y))
        return p.name, round(math.hypot(p.x - x, p.y - y), 2)

    def envelope() -> tuple[float, float]:
        st = _call(robot.state)
        return st["max_speed_m_s"], st["max_turn_rate_rad_s"]

    def need_armed() -> None:  # checked again when the goal is sent
        if not _call(robot.state)["armed"]:
            raise ToolError(NOT_ARMED)

    # ---------------- reads ----------------
    def robot_status() -> dict:
        out = _call(robot.state)
        nav = robot.nav()
        out["navigator"] = ({k: nav[k] for k in ("state", "label", "remaining_m", "reason")}
                            if nav is not None else "no status from the navigator")
        return out

    def where_am_i() -> dict:
        pose = _call(robot.pose)
        near = nearest(pose["x_m"], pose["y_m"])
        if near is not None:
            pose["nearest_place"], pose["nearest_place_distance_m"] = near
        return pose

    def list_places() -> dict:
        return {"frame": "odom", "places": [
            {"name": p.name, "x_m": p.x, "y_m": p.y, "note": p.note} for p in robot.places.values()]}

    def sensors(name: str | None = None) -> dict:
        if name is None:
            return {"sensors": robot.sensor_names()}
        return _call(robot.read_sensor, name)

    reg.add(Tool("robot_status", "is the base armed, its devices ready, its speed limits, its last "
                 "event, and what the navigator is doing", {}, [], robot_status))
    reg.add(Tool("where_am_i", "the robot's position and heading from odometry, and the nearest named "
                 "place", {}, [], where_am_i))
    reg.add(Tool("list_places", "the named places the robot can go to", {}, [], list_places))
    reg.add(Tool("sensors", "with no arguments, list the sensors and joints; with name, read that one",
                 {"name": S("an exact sensor or joint name from the list")}, [], sensors,
                 entities=lambda a: [] if "name" not in a else [
                     ("sensor", a["name"], a["name"].lower() in [n.lower() for n in robot.sensor_names()],
                      robot.sensor_names())]))

    # ---------------- motion ----------------
    def goto_limits(a: dict) -> str | None:
        p = robot.places.get(a["place"].lower())
        if p is None:
            return None  # the entity check asks about it
        if not _call(robot.state)["armed"]:
            return NOT_ARMED
        if "speed_m_s" in a:
            vmax, _ = envelope()
            if not 0 < a["speed_m_s"] <= vmax:
                return f"speed {a['speed_m_s']} m/s is outside the base's envelope (0 to {vmax} m/s)"
        pose = _call(robot.pose)
        d = math.hypot(p.x - pose["x_m"], p.y - pose["y_m"])
        if d > MAX_GOAL_M:
            return f"{p.name} is {d:.1f} m away, more than {MAX_GOAL_M:.0f} m"
        return None

    def go_to(place: str, speed_m_s: float = 0.0) -> dict:
        p = robot.places[place.lower()]
        need_armed()
        out = _call(robot.go, GOTO, x=p.x, y=p.y, speed=speed_m_s, label=p.name)
        if out["state"] != "arrived":
            raise ToolError(f"the navigator did not get there: {out['state']} ({out['reason']})")
        return {**out, "place": p.name, "place_x_m": p.x, "place_y_m": p.y}

    def go_to_readback(a: dict, data: dict) -> tuple[bool, str]:
        pose = _call(robot.pose)
        d = math.hypot(data["place_x_m"] - pose["x_m"], data["place_y_m"] - pose["y_m"])
        if d <= ARRIVE_TOLERANCE_M:
            return True, f"the navigator reports arrived and odometry puts the robot {d:.2f} m from the {data['place']}"
        return False, f"odometry puts the robot {d:.2f} m from the {data['place']}, more than {ARRIVE_TOLERANCE_M} m"

    reg.add(Tool("go_to", "drive to a named place; the places are: "
                 + ", ".join(place_names()) + " (the base must be armed)",
                 {"place": S("the place's name"),
                  "speed_m_s": N("optional speed in m/s")}, ["place"], go_to, risk=Risk.MOTION,
                 entities=lambda a: [("place", a["place"], a["place"].lower() in robot.places, place_names())],
                 limits=goto_limits, readback=go_to_readback, changes_state=True))

    def move_limits(a: dict) -> str | None:
        has_d, has_t = "distance_m" in a, "turn_deg" in a
        if has_d == has_t:
            return "give exactly one of distance_m or turn_deg"
        if has_d and not 0 < abs(a["distance_m"]) <= MAX_GOAL_M:
            return f"distance {a['distance_m']} m is outside 0 to {MAX_GOAL_M:.0f} m"
        if has_t and not 0 < abs(a["turn_deg"]) <= MAX_TURN_DEG:
            return f"turn {a['turn_deg']} degrees is outside 0 to {MAX_TURN_DEG:.0f} degrees"
        if not _call(robot.state)["armed"]:
            return NOT_ARMED
        if "speed_m_s" in a:
            if has_t:
                return "speed_m_s applies to distances, not turns"
            vmax, _ = envelope()
            if not 0 < a["speed_m_s"] <= vmax:
                return f"speed {a['speed_m_s']} m/s is outside the base's envelope (0 to {vmax} m/s)"
        return None

    def move(distance_m: float | None = None, turn_deg: float | None = None, speed_m_s: float = 0.0) -> dict:
        need_armed()
        start = _call(robot.pose)
        if distance_m is not None:
            out = _call(robot.go, MOVE, distance=distance_m, speed=speed_m_s, label="move")
        else:
            out = _call(robot.go, TURN, angle=math.radians(turn_deg), label="turn")
        if out["state"] != "arrived":
            raise ToolError(f"the navigator did not finish: {out['state']} ({out['reason']})")
        return {**out, "start": start}

    def move_readback(a: dict, data: dict) -> tuple[bool, str]:
        pose, start = _call(robot.pose), data["start"]
        if "distance_m" in a:
            d = math.hypot(pose["x_m"] - start["x_m"], pose["y_m"] - start["y_m"])
            if abs(d - abs(a["distance_m"])) <= MOVE_TOLERANCE_M:
                return True, f"odometry shows the robot moved {d:.2f} m"
            return False, f"odometry shows {d:.2f} m moved, not {abs(a['distance_m'])} m"
        turned = (pose["heading_deg"] - start["heading_deg"] + 180.0) % 360.0 - 180.0
        want = (a["turn_deg"] + 180.0) % 360.0 - 180.0
        err = abs((turned - want + 180.0) % 360.0 - 180.0)
        if err <= TURN_TOLERANCE_DEG:
            return True, f"odometry shows the heading changed by {turned:.0f} degrees"
        return False, f"odometry shows the heading changed by {turned:.0f} degrees, not {a['turn_deg']}"

    reg.add(Tool("move", "drive straight by distance_m metres (negative is backwards), OR turn in "
                 "place by turn_deg degrees (positive is left, negative is right); give only one "
                 "of them (the base must be armed)",
                 {"distance_m": N("metres to drive"), "turn_deg": N("degrees to turn"),
                  "speed_m_s": N("optional speed in m/s, for distances")}, [], move, risk=Risk.MOTION,
                 limits=move_limits, readback=move_readback, changes_state=True))

    # ---------------- stop and arm ----------------
    def stop() -> dict:
        return robot.cancel()

    def stop_readback(a: dict, data: dict) -> tuple[bool, str]:
        end = robot.bus.clock() + 2.0
        while True:
            try:
                pose = robot.pose()
                nav = robot.nav()
                if (abs(pose["speed_m_s"]) < 0.02 and abs(pose["turn_rate_rad_s"]) < 0.05
                        and (nav is None or nav["state"] != "driving")):
                    return True, "odometry shows the robot standing still"
            except RobotError as exc:
                if robot.bus.clock() >= end:
                    return False, f"I could not read the robot back: {exc}"
            if robot.bus.clock() >= end:
                return False, "odometry still shows motion"
            robot.sleep(0.05)

    reg.add(Tool("stop", "stop the robot now (cancels any goal)", {}, [], stop, risk=Risk.SAFE,
                 readback=stop_readback, changes_state=True))

    def arm(armed: bool) -> dict:
        if armed:
            return _call(robot.arm, "AIRA-R asks to arm the base so it can drive")
        return robot.disarm()

    def arm_readback(a: dict, data: dict) -> tuple[bool, str]:
        want = a["armed"]
        st = robot.wait_state(lambda s: s["armed"] == want, 3.0)
        if st is not None:
            return True, f"the base reports itself {'armed' if want else 'disarmed'}"
        try:
            last = robot.state()["last_event"]
        except RobotError as exc:
            return False, f"I could not read the base back: {exc}"
        return False, f"the base does not report itself {'armed' if want else 'disarmed'} (last event: {last})"

    reg.add(Tool("arm", "armed true: ask the operator to arm the base so it can drive (you call it, "
                 "the operator approves); armed false: disarm the base at once",
                 {"armed": {"type": "boolean", "description": "true to arm, false to disarm"}}, ["armed"],
                 arm, risk=lambda a: Risk.OPERATOR if a.get("armed") else Risk.SAFE,
                 readback=arm_readback, changes_state=True))
    return reg
