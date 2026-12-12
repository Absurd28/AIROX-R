# SPDX-License-Identifier: Apache-2.0
"""airar.bus: keys and type hashes as Core makes them, defaults, round trips."""
from __future__ import annotations

import math
import sys
from pathlib import Path

from airar.bus import Bus

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts" / "msggen"))
import msggen  # noqa: E402


def test_keys_match_core(store, session):
    bus = Bus(None, store=store, session=session)
    # The same hash Core's generated headers carry (msggen), for our own types too.
    msgs = [msggen.parse_msg(p) for p in sorted(REPO.glob("msgs/*/msg/*.msg"))]
    by_name = {m.full_name: m for m in msgs}
    for name in ("airoxr_msgs/NavGoal", "airoxr_msgs/BaseState", "airoxr_msgs/ConfirmRequest",
                 "nav_msgs/Odometry"):
        pkg, msg = name.split("/")
        typename = f"{pkg}/msg/{msg}"
        want = msggen.type_hash(by_name[name], by_name)
        assert bus.key("/nav/goal", typename).endswith("/" + want)
    assert bus.key("/nav/goal", "airoxr_msgs/msg/NavGoal").startswith(
        "0/nav/goal/airoxr_msgs::msg::dds_::NavGoal_/RIHS01_")


def test_make_defaults_and_round_trip(store, session):
    bus = Bus(None, store=store, session=session)
    odom = bus.make("nav_msgs/msg/Odometry", child_frame_id="base_link")
    assert odom.pose.covariance.shape == (36,)
    assert odom.header.frame_id == ""
    got = []
    bus.subscribe("/odom", "nav_msgs/msg/Odometry", got.append)
    odom.pose.pose.position.x = 1.5
    bus.publish("/odom", "nav_msgs/msg/Odometry", odom)
    assert len(got) == 1 and math.isclose(got[0].pose.pose.position.x, 1.5)
    s = bus.latest("/odom")
    assert s is not None and s.age_s >= 0
    goal = bus.make("airoxr_msgs/msg/NavGoal", id="g", kind=0, x=2.0, y=1.0, label="charger")
    assert bus.decode("airoxr_msgs/msg/NavGoal",
                      bus.encode("airoxr_msgs/msg/NavGoal", goal)).label == "charger"


def test_malformed_sample_is_dropped(store, session):
    bus = Bus(None, store=store, session=session)
    bus.subscribe("/odom", "nav_msgs/msg/Odometry")
    session.put(bus.key("/odom", "nav_msgs/msg/Odometry"), b"\x00\x01\x00\x00\x01")
    assert bus.latest("/odom") is None
