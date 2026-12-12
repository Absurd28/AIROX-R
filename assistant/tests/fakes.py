# SPDX-License-Identifier: Apache-2.0
"""A fake rover, confirmer and model for AIRA-R's unit tests (no zenohd, no llama-server).

The rover answers on the same topics as base_controller and the navigator, through airar.bus
over an in-memory session, and checks arming tokens with the operator's public key as the base
does: a token signed with another key leaves it disarmed.
"""
from __future__ import annotations

import importlib.util
import json
import math
import time
from pathlib import Path
from types import SimpleNamespace

from nacl.exceptions import BadSignatureError
from nacl.signing import SigningKey, VerifyKey

from airar.bus import Bus
from airar.llm import Completion, LLMError

REPO = Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("airoxr_confirm", REPO / "scripts" / "airoxr-confirm.py")
confirm = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(confirm)

OPERATOR_SEED = bytes(range(32))
FORGER_SEED = bytes(range(100, 132))


class FakeClock:
    def __init__(self):
        self.t = 1000.0
        self.on_tick = None  # the rover keeps publishing while time passes

    def __call__(self) -> float:
        return self.t

    def sleep(self, s: float) -> None:
        self.t += s
        if self.on_tick is not None:
            self.on_tick()


def quat(yaw: float):
    return SimpleNamespace(x=0.0, y=0.0, z=math.sin(yaw / 2), w=math.cos(yaw / 2))


class FakeRover:
    """base_controller + navigator, answering instantly."""

    def __init__(self, bus: Bus, *, armed: bool = False, max_linear: float = 0.5):
        self.bus = bus
        self.armed = armed
        self.max_linear = max_linear
        self.x = self.y = self.yaw = 0.0
        self.miss = 0.0          # how far from a goal it really ends up
        self.goals: list = []
        self.cancels = 0
        self.last_event = "none"
        self.used_nonces: set[bytes] = set()
        self.verify_key = VerifyKey(bytes(SigningKey(OPERATOR_SEED).verify_key))
        self.nav_state, self.nav_id, self.nav_reason = 0, "", ""
        self.answer = "yes"      # the confirmer's answer
        self.confirm_seed = OPERATOR_SEED
        self.confirmer_on = True
        self.nav_on = True
        self.stale: set[str] = set()
        bus.subscribe("/nav/goal", "airoxr_msgs/msg/NavGoal", self.on_goal)
        bus.subscribe("/nav/cancel", "std_msgs/msg/String", self.on_cancel)
        bus.subscribe("/base/arm", "airoxr_msgs/msg/ArmRequest", self.on_arm)
        bus.subscribe("/confirm/request", "airoxr_msgs/msg/ConfirmRequest", self.on_confirm)

    # ---- what the robot publishes ----
    def publish_all(self) -> None:
        b = self.bus
        if "/odom" not in self.stale:
            o = b.make("nav_msgs/msg/Odometry", child_frame_id="base_link")
            o.header.frame_id = "odom"
            o.pose.pose.position.x, o.pose.pose.position.y = self.x, self.y
            q = quat(self.yaw)
            o.pose.pose.orientation.z, o.pose.pose.orientation.w = q.z, q.w
            b.publish("/odom", "nav_msgs/msg/Odometry", o)
        if "/base/state" not in self.stale:
            b.publish("/base/state", "airoxr_msgs/msg/BaseState", b.make(
                "airoxr_msgs/msg/BaseState", armed=self.armed, devices_ready=True,
                max_linear=self.max_linear, max_angular=2.0, last_event=self.last_event))
        if "/imu" not in self.stale:
            imu = b.make("sensor_msgs/msg/Imu")
            imu.linear_acceleration.z = 9.81
            b.publish("/imu", "sensor_msgs/msg/Imu", imu)
        if "/joint_states" not in self.stale:
            import numpy as np
            js = b.make("sensor_msgs/msg/JointState", name=["left_wheel", "right_wheel"],
                        position=np.array([1.5, 1.6]), velocity=np.array([0.0, 0.0]),
                        effort=np.array([], dtype=np.float64))
            b.publish("/joint_states", "sensor_msgs/msg/JointState", js)
        if self.nav_on:
            self._status()

    def _status(self) -> None:
        self.bus.publish("/nav/status", "airoxr_msgs/msg/NavStatus", self.bus.make(
            "airoxr_msgs/msg/NavStatus", id=self.nav_id, state=self.nav_state, reason=self.nav_reason))

    # ---- what it answers ----
    def on_goal(self, g) -> None:
        if getattr(self, "drop_goals", 0) > 0:  # this copy was lost on the way
            self.drop_goals -= 1
            return
        if self.goals and self.goals[-1].id == g.id:  # a resend: decided once, as the navigator does
            if self.nav_on:
                self.publish_all()
            return
        self.goals.append(g)
        if not self.nav_on:
            return
        self.nav_id = g.id
        if not self.armed:
            self.nav_state, self.nav_reason = 3, "refused:not-armed"
        else:
            if g.kind == 0:
                self.x, self.y = g.x + self.miss, g.y
            elif g.kind == 1:
                d = g.distance + self.miss
                self.x += d * math.cos(self.yaw)
                self.y += d * math.sin(self.yaw)
            else:
                self.yaw = math.remainder(self.yaw + g.angle, 2 * math.pi)
            self.nav_state, self.nav_reason = 2, "arrived"
        self.publish_all()

    def on_cancel(self, _msg) -> None:
        self.cancels += 1
        if self.nav_state == 1:
            self.nav_state, self.nav_reason = 4, "cancelled"
        self.publish_all()

    def on_arm(self, req) -> None:
        if not req.arm:
            self.armed = False
            self.last_event = "base/disarm:none"
            self.publish_all()
            return
        raw = self.bus.encode("airoxr_msgs/msg/SignedConfirmation", req.confirmation)
        token, sig = raw[:-64], raw[-64:]
        nonce = bytes(req.confirmation.token.nonce)
        try:
            self.verify_key.verify(token, sig)
            ok = (req.confirmation.token.action == "base/arm" and nonce not in self.used_nonces
                  and req.confirmation.token.expires.sec > time.time())
        except BadSignatureError:
            ok = False
        if ok:
            self.used_nonces.add(nonce)
            self.armed = True
            self.last_event = "base/arm:none"
        else:
            self.last_event = "base/arm:refused"
        self.publish_all()

    def on_confirm(self, req) -> None:
        if not self.confirmer_on:
            return
        ok, reason, signed = confirm.decide(req, self.answer, ("base/arm",), self.confirm_seed, 1, 60,
                                            time.time_ns())
        self.bus.publish("/confirm/reply", "airoxr_msgs/msg/ConfirmReply",
                         confirm.reply_msg(self.bus, req, ok, reason, signed))


class FakeLLM:
    """Scripted model steps; agreement samples (seed >= 1000) repeat the last step unless given."""

    def __init__(self, steps: list[dict], samples: list[dict] | None = None, down: bool = False):
        self.steps = list(steps)
        self.samples = list(samples or [])
        self.down = down
        self.calls: list[dict] = []
        self.last: dict | None = None

    def chat(self, messages, schema=None, *, temperature=0.0, max_tokens=400, seed=None) -> Completion:
        self.calls.append({"messages": messages, "schema": schema, "seed": seed})
        if self.down:
            raise LLMError("model server unreachable at http://127.0.0.1:8080: connection refused")
        if seed is not None and seed >= 1000:
            data = self.samples.pop(0) if self.samples else self.last
        else:
            if not self.steps:
                raise AssertionError("the fake model ran out of steps")
            data = self.steps.pop(0)
            self.last = data
        return Completion(json.dumps(data), data, 0, 0, 0, 0.0)


def call(tool: str, **args) -> dict:
    return {"tool": tool, "args": args}


def reply(text: str) -> dict:
    return call("reply", text=text)
