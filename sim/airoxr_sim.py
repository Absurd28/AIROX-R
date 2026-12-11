#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""MuJoCo simulator for the AIROX-R reference rover, served over Zenoh.

The rover's devices are the "hardware" of the device layer's sim backend
(core/include/airoxr/hal_sim.hpp). Every key is airoxr/sim/<robot>/<device>
and carries a CDR message from msgs/airoxr_msgs:

  in   left_fwd, left_rev, right_fwd, right_rev   SimPwm (H-bridge inputs)
  out  left_enc, right_enc                         SimEncoder (100 Hz)
  out  imu                                         SimImu (100 Hz)
  out  pose                                        SimPose (ground truth, for checks)

Physics steps at 500 Hz in real time. A PWM output holds its last value, as
a real one does: stopping the rover is the controller's job.

  airoxr_sim.py [--connect tcp/127.0.0.1:7447] [--robot rover] [--duration S]
"""
from __future__ import annotations

import argparse
import math
import signal
import sys
import threading
import time
from pathlib import Path

import mujoco
import numpy as np
from rosbags.typesys import Stores, get_typestore, get_types_from_msg

ROOT = Path(__file__).resolve().parent.parent
MODEL = Path(__file__).resolve().parent / "models" / "rover.xml"
PWM_DEVICES = ("left_fwd", "left_rev", "right_fwd", "right_rev")
PUBLISH_PERIOD_S = 0.01


def make_typestore():
    """rosbags type store with AIROX-R's sim messages, for CDR."""
    store = get_typestore(Stores.EMPTY)
    for name in ("SimPwm", "SimEncoder", "SimImu", "SimPose"):
        path = ROOT / "msgs" / "airoxr_msgs" / "msg" / f"{name}.msg"
        store.register(get_types_from_msg(path.read_text(encoding="utf-8"),
                                          f"airoxr_msgs/msg/{name}"))
    return store


class Rover:
    """The rover's physics, with no networking (pytest drives this directly)."""

    def __init__(self, model_path: Path = MODEL):
        self.model = mujoco.MjModel.from_xml_path(str(model_path))
        self.data = mujoco.MjData(self.model)
        self.duty = dict.fromkeys(PWM_DEVICES, 0.0)
        self._left = self.model.actuator("left_motor").id
        self._right = self.model.actuator("right_motor").id

    @property
    def time(self) -> float:
        return float(self.data.time)

    def set_pwm(self, device: str, period_ns: int, pulse_ns: int) -> bool:
        """Apply an H-bridge input. False (and no change) if it makes no sense."""
        if device not in self.duty or period_ns <= 0 or not 0 <= pulse_ns <= period_ns:
            return False
        self.duty[device] = pulse_ns / period_ns
        return True

    def step(self, n: int = 1) -> None:
        left = self.duty["left_fwd"] - self.duty["left_rev"]
        right = self.duty["right_fwd"] - self.duty["right_rev"]
        self.data.ctrl[self._left] = max(-1.0, min(1.0, left))
        self.data.ctrl[self._right] = max(-1.0, min(1.0, right))
        mujoco.mj_step(self.model, self.data, nstep=n)

    def encoder(self, side: str) -> float:
        return float(self.data.sensor(f"{side}_wheel_pos").data[0])

    def imu(self) -> tuple[list[float], list[float]]:
        return (list(map(float, self.data.sensor("accel").data)),
                list(map(float, self.data.sensor("gyro").data)))

    def pose(self) -> tuple[float, float, float]:
        q = self.data.qpos
        w, x, y, z = (float(v) for v in q[3:7])
        yaw = math.atan2(2 * (w * z + x * y), 1 - 2 * (y * y + z * z))
        return float(q[0]), float(q[1]), yaw


class Server:
    """Runs a Rover in real time and connects its devices to Zenoh."""

    def __init__(self, rover: Rover, session, robot: str):
        self.rover = rover
        self.session = session
        self.robot = robot
        self.store = make_typestore()
        self.lock = threading.Lock()
        self.pwm_count = 0
        self.prefix = f"airoxr/sim/{robot}/"
        self.pubs = {name: session.declare_publisher(self.prefix + name)
                     for name in ("left_enc", "right_enc", "imu", "pose")}
        self.subs = [session.declare_subscriber(self.prefix + name, self._on_pwm)
                     for name in PWM_DEVICES]

    def _on_pwm(self, sample) -> None:
        device = str(sample.key_expr).rsplit("/", 1)[-1]
        try:
            msg = self.store.deserialize_cdr(sample.payload.to_bytes(),
                                             "airoxr_msgs/msg/SimPwm")
        except Exception:  # not a SimPwm: ignore it, never guess
            return
        with self.lock:
            if self.rover.set_pwm(device, int(msg.period_ns), int(msg.pulse_ns)):
                self.pwm_count += 1

    def _put(self, name: str, msg, typename: str) -> None:
        self.pubs[name].put(bytes(self.store.serialize_cdr(msg, typename)))

    def publish(self) -> None:
        T = self.store.types
        with self.lock:
            stamp = int(self.rover.time * 1e9)
            left, right = self.rover.encoder("left"), self.rover.encoder("right")
            accel, gyro = self.rover.imu()
            x, y, yaw = self.rover.pose()
        enc = T["airoxr_msgs/msg/SimEncoder"]
        self._put("left_enc", enc(stamp_ns=stamp, position_rad=left), "airoxr_msgs/msg/SimEncoder")
        self._put("right_enc", enc(stamp_ns=stamp, position_rad=right), "airoxr_msgs/msg/SimEncoder")
        self._put("imu", T["airoxr_msgs/msg/SimImu"](
            stamp_ns=stamp, accel=np.array(accel, dtype=np.float64),
            gyro=np.array(gyro, dtype=np.float64)), "airoxr_msgs/msg/SimImu")
        self._put("pose", T["airoxr_msgs/msg/SimPose"](stamp_ns=stamp, x=x, y=y, yaw=yaw),
                  "airoxr_msgs/msg/SimPose")

    def run(self, duration: float | None, stop: threading.Event) -> float:
        """Step in real time until duration (simulated s) or stop. Returns the
        worst lag behind real time, in seconds."""
        dt = float(self.rover.model.opt.timestep)
        steps_per_pub = max(1, round(PUBLISH_PERIOD_S / dt))
        start = time.monotonic()
        worst_lag = 0.0
        while not stop.is_set() and (duration is None or self.rover.time < duration):
            with self.lock:
                self.rover.step(steps_per_pub)
            self.publish()
            ahead = self.rover.time - (time.monotonic() - start)
            if ahead > 0:
                time.sleep(ahead)
            else:
                worst_lag = max(worst_lag, -ahead)
        return worst_lag


def open_session(connect: str):
    import zenoh

    conf = zenoh.Config()
    conf.insert_json5("mode", '"client"')
    conf.insert_json5("connect/endpoints", f'["{connect}"]')
    conf.insert_json5("scouting/multicast/enabled", "false")
    return zenoh.open(conf)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--connect", default="tcp/127.0.0.1:7447", help="Zenoh router")
    ap.add_argument("--robot", default="rover")
    ap.add_argument("--duration", type=float, default=None, help="simulated seconds (default: forever)")
    args = ap.parse_args(argv)

    stop = threading.Event()
    signal.signal(signal.SIGTERM, lambda *_: stop.set())
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    session = open_session(args.connect)
    server = Server(Rover(), session, args.robot)
    print(f"airoxr_sim: running {args.robot} on {args.connect} (zid {session.zid()})", flush=True)
    lag = server.run(args.duration, stop)
    x, y, yaw = server.rover.pose()
    print(f"airoxr_sim: stopped at t={server.rover.time:.2f} s, pose x={x:.3f} y={y:.3f} "
          f"yaw={yaw:.3f}, {server.pwm_count} PWM updates, worst lag {lag * 1000:.0f} ms",
          flush=True)
    session.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
