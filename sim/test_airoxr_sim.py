# SPDX-License-Identifier: Apache-2.0
"""The rover's physics and message encoding (no network needed)."""
from __future__ import annotations

import math

import numpy as np
import pytest

from airoxr_sim import PWM_DEVICES, Rover, make_typestore

PERIOD = 50_000  # 20 kHz, in ns


def drive(rover: Rover, left: float, right: float, seconds: float) -> None:
    for side, duty in (("left", left), ("right", right)):
        fwd, rev = (duty, 0.0) if duty >= 0 else (0.0, -duty)
        assert rover.set_pwm(f"{side}_fwd", PERIOD, round(fwd * PERIOD))
        assert rover.set_pwm(f"{side}_rev", PERIOD, round(rev * PERIOD))
    rover.step(round(seconds / rover.model.opt.timestep))


def test_at_rest() -> None:
    rover = Rover()
    rover.step(500)
    x, y, yaw = rover.pose()
    assert abs(x) < 1e-3 and abs(y) < 1e-3 and abs(yaw) < 1e-3
    accel, gyro = rover.imu()
    assert accel[2] == pytest.approx(9.81, abs=0.1)  # an IMU at rest feels gravity
    # Soft contacts settle for a moment after the start: well under real IMU noise.
    assert max(abs(g) for g in gyro) < 0.02


def test_half_duty_drives_straight_forward() -> None:
    rover = Rover()
    drive(rover, 0.5, 0.5, 2.0)
    x, y, yaw = rover.pose()
    assert x > 0.5
    assert abs(y) < 0.02 and abs(yaw) < math.radians(2)
    left, right = rover.encoder("left"), rover.encoder("right")
    assert left > 10 and left == pytest.approx(right, rel=0.02)
    # Rolling without much slip: distance ~ wheel angle * radius (0.05 m).
    assert x == pytest.approx(left * 0.05, rel=0.1)


def test_reverse() -> None:
    rover = Rover()
    drive(rover, -0.5, -0.5, 1.0)
    assert rover.pose()[0] < -0.2
    assert rover.encoder("left") < 0


def test_opposite_wheels_turn_left() -> None:
    rover = Rover()
    drive(rover, -0.3, 0.3, 1.0)
    x, y, yaw = rover.pose()
    assert yaw > 0.5  # counter-clockwise, seen from above
    assert math.hypot(x, y) < 0.15
    assert rover.imu()[1][2] > 0.5  # gyro z


def test_pwm_holds_until_changed() -> None:
    rover = Rover()
    drive(rover, 0.5, 0.5, 0.5)
    rover.step(250)  # nothing new: keeps driving
    x1 = rover.pose()[0]
    rover.step(250)
    assert rover.pose()[0] > x1


def test_bad_pwm_is_refused() -> None:
    rover = Rover()
    assert not rover.set_pwm("left_fwd", 1000, 2000)
    assert not rover.set_pwm("left_fwd", 0, 0)
    assert not rover.set_pwm("left_middle", 1000, 500)
    assert all(rover.duty[d] == 0.0 for d in PWM_DEVICES)


def test_cdr_round_trip() -> None:
    store = make_typestore()
    T = store.types
    pwm = T["airoxr_msgs/msg/SimPwm"](period_ns=50000, pulse_ns=12500)
    raw = bytes(store.serialize_cdr(pwm, "airoxr_msgs/msg/SimPwm"))
    # Same bytes as Core's encoder: 4-byte header, then two little-endian uint32.
    assert raw == bytes([0, 1, 0, 0]) + (50000).to_bytes(4, "little") + (12500).to_bytes(4, "little")
    imu = T["airoxr_msgs/msg/SimImu"](stamp_ns=7, accel=np.array([0.0, 0.5, 9.75]),
                                      gyro=np.array([0.0, 0.0, -1.5]))
    back = store.deserialize_cdr(bytes(store.serialize_cdr(imu, "airoxr_msgs/msg/SimImu")),
                                 "airoxr_msgs/msg/SimImu")
    assert back.stamp_ns == 7 and list(back.accel) == [0.0, 0.5, 9.75]
