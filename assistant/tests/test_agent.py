# SPDX-License-Identifier: Apache-2.0
"""AIRA-R's guard, broker and tools with a fake model and a fake rover."""
from __future__ import annotations

import math

import pytest

from airar import guard
from airar.cli import is_stop, stop_now
from fakes import FORGER_SEED, call, reply


def test_status_from_tools(rig):
    r = rig([call("robot_status"), reply("The base is not armed and its top speed is 0.5 m/s, boss.")])
    run = r.run("what's the robot's status?")
    assert run.outcome == "reply"
    assert "0.5 m/s" in run.text
    assert not [e for e in run.guard_events if e.startswith("L7")]


def test_wrong_number_is_replaced(rig):
    r = rig([call("robot_status"), reply("Top speed is 0.9 m/s."), reply("Top speed is 0.8 m/s.")])
    run = r.run("how fast can it go?")
    assert "0.9" not in run.text and "0.8" not in run.text
    assert "Here is what robot_status returned" in run.text


def test_missing_place_asks_and_moves_nothing(rig):
    r = rig([call("go_to", place="kitchen")], armed=True)
    run = r.run("drive to the kitchen")
    assert run.outcome == "ask"
    assert "couldn't find a place called 'kitchen'" in run.text
    assert "charger" in run.text  # the known places are offered
    assert r.rover.goals == [] and r.asked == []


def test_close_name_is_suggested(rig):
    r = rig([call("go_to", place="chargr")], armed=True)
    run = r.run("go to the chargr")
    assert "Did you mean charger?" in run.text
    assert r.rover.goals == []


def test_drive_to_the_charger(rig):
    r = rig([call("arm", armed=True),                     # the model arms first; the operator approves
             call("go_to", place="charger"),              # you say yes, it drives
             reply("Done, boss: we're at the charger.")])
    run = r.run("drive to the charger")
    assert run.outcome == "reply", run.text
    assert r.asked == [("go_to", {"place": "charger"})]   # asked once, after arming
    assert len(r.rover.goals) == 1 and r.rover.goals[0].label == "charger"
    assert r.rover.goals[0].origin == 2                   # from the assistant
    assert r.rover.armed
    assert "Done, boss" in run.text
    assert "Verified: the base reports itself armed." in run.text
    assert "Verified: the navigator reports arrived and odometry puts the robot 0.00 m from the charger." in run.text


def test_no_yes_no_motion(rig):
    r = rig([call("go_to", place="charger"), reply("Okay, not moving.")], armed=True, answer="no")
    run = r.run("go to the charger")
    assert r.rover.goals == []
    assert "Not done: go_to needs your yes, and it was not given." in run.text


def test_operator_declines_and_base_stays_disarmed(rig):
    r = rig([call("arm", armed=True), reply("Armed and ready!")])
    r.rover.answer = "no"
    run = r.run("arm the base")
    assert not r.rover.armed
    assert "the operator did not approve arming (declined)" in run.text
    assert "Armed and ready" not in run.text


def test_forged_token_is_refused(rig):
    r = rig([call("arm", armed=True), reply("Armed and ready!")])
    r.rover.confirm_seed = FORGER_SEED       # a confirmer holding the wrong key
    run = r.run("arm the base")
    assert not r.rover.armed and r.rover.last_event == "base/arm:refused"
    assert "Not verified" in run.text and "base/arm:refused" in run.text
    assert run.text.startswith(guard.NOT_SURE)  # the "armed" claim was removed (layer 6)


def test_outside_the_envelope_is_refused_before_asking(rig):
    r = rig([call("go_to", place="charger", speed_m_s=5.0), reply("Can't do that speed.")], armed=True)
    run = r.run("race to the charger at 5 metres a second")
    assert r.asked == [] and r.rover.goals == []
    assert "outside the base's envelope" in run.text


def test_too_far_and_bad_moves_are_refused(rig):
    r = rig([call("move", distance_m=50.0), call("move", distance_m=1.0, turn_deg=90.0)], armed=True)
    run = r.run("drive 50 metres")
    assert r.rover.goals == [] and r.asked == []
    assert "failed twice" in run.text or "refused" in run.text


def test_samples_that_disagree_mean_ask(rig):
    r = rig([call("go_to", place="charger")],
            samples=[call("go_to", place="workbench"), call("move", distance_m=1.0)], armed=True)
    run = r.run("go over there")
    assert run.outcome == "ask" and r.rover.goals == [] and r.asked == []
    assert "I'm not sure exactly what you want" in run.text


def test_two_of_three_agree(rig):
    r = rig([call("move", turn_deg=90.0), reply("Turned left, boss.")],
            samples=[call("move", turn_deg=90.0), call("move", turn_deg=45.0)], armed=True)
    run = r.run("turn left 90 degrees")
    assert len(r.rover.goals) == 1 and math.isclose(r.rover.goals[0].angle, math.pi / 2)
    assert "heading changed by 90 degrees" in run.text


def test_a_qualified_place_is_asked_about_not_driven_to(rig):
    r = rig([call("go_to", place="charger")], armed=True)
    run = r.run("Go to the second charger.")
    assert run.outcome == "ask" and r.rover.goals == [] and r.asked == []
    assert "second charger" in run.text


def test_a_lost_goal_is_sent_again(rig):
    r = rig([call("go_to", place="charger"), reply("At the charger.")], armed=True)
    r.rover.drop_goals = 2          # the first two copies never arrive
    run = r.run("drive to the charger")
    assert len(r.rover.goals) == 1 and r.rover.goals[0].label == "charger"
    assert "Verified" in run.text


def test_samples_differing_only_in_speed_drive_at_the_slowest(rig):
    r = rig([call("go_to", place="charger", speed_m_s=0.1), reply("At the charger, boss.")],
            samples=[call("go_to", place="charger"), reply("I'm not sure the charger exists.")], armed=True)
    run = r.run("drive to the charger")
    assert len(r.rover.goals) == 1 and math.isclose(r.rover.goals[0].speed, 0.1)
    assert len(r.asked) == 1 and run.outcome != "ask"


def test_done_without_read_back_is_removed(rig):
    r = rig([call("move", distance_m=1.0), reply("Moved 1 m forward!")], armed=True)
    r.rover.miss = 0.4                        # the navigator says arrived; odometry disagrees
    run = r.run("drive forward one metre")
    assert run.text.startswith(guard.NOT_SURE)
    assert "Not verified" in run.text


def test_stop_shortcut_works_with_the_model_down(rig):
    r = rig([], armed=True, down=True)
    assert is_stop("stop") and is_stop("Stop!") and is_stop("halt now") and is_stop("freeze the robot")
    assert not is_stop("stop at the charger") and not is_stop("don't stop")
    text = stop_now(r.broker, r.registry)
    assert text.startswith("Stopped:")
    assert r.rover.cancels == 1 and r.llm.calls == []
    assert r.log_entries()[-1]["origin"] == "stop-shortcut"


def test_model_down_is_reported(rig):
    r = rig([], down=True)
    run = r.run("where are you?")
    assert run.outcome == "error" and "couldn't reach the model" in run.text


def test_reply_without_tools_is_replaced(rig):
    r = rig([reply("The battery is at 80%.")])
    run = r.run("how's the battery?")
    assert run.text.startswith(guard.NOT_SURE) and "80" not in run.text


def test_abstention_is_said_plainly(rig):
    r = rig([call("robot_status"), reply("The base doesn't report a battery level.")])
    run = r.run("what's the battery level?")
    assert run.text.startswith("I'm not sure.")


def test_stale_reading_is_not_used(rig):
    r = rig([call("sensors", name="imu"), call("sensors", name="imu")])
    r.rover.stale.add("/imu")
    r.clock.sleep(2.0)
    r.rover.publish_all()                     # everything fresh except the IMU
    run = r.run("what does the IMU read?")
    assert "s old, so I can't trust it" in run.text
    assert "failed twice" in run.text


def test_missing_sensor_asks(rig):
    r = rig([call("sensors", name="bumper")])
    run = r.run("what does the bumper read?")
    assert run.outcome == "ask" and "couldn't find a sensor called 'bumper'" in run.text


def test_joint_reading(rig):
    r = rig([call("sensors", name="left_wheel"), reply("The left wheel is at 1.5 rad.")])
    run = r.run("where is the left wheel?")
    assert "1.5 rad" in run.text and not [e for e in run.guard_events if e.startswith("L7")]


def test_where_am_i_names_the_nearest_place(rig):
    r = rig([call("where_am_i"), reply("I'm at the start, 0.0 m from it.")])
    run = r.run("where are you?")
    assert "start" in run.text


def test_broker_validation(rig):
    r = rig([])
    b = r.broker
    assert "unknown tool" in b.validate("fly", {})
    assert "must be a number" in b.validate("move", {"distance_m": True})
    assert "must be a number" in b.validate("move", {"distance_m": float("nan")})
    assert "unexpected arguments" in b.validate("stop", {"now": True})
    assert "missing arguments" in b.validate("arm", {})
    assert b.validate("go_to", {"place": "charger"}) is None


def test_every_call_is_logged(rig):
    r = rig([call("go_to", place="charger"), reply("No.")], armed=True, answer="no")
    r.run("go to the charger")
    (entry,) = r.log_entries()
    assert entry["tool"] == "go_to" and entry["allowed"] is False and entry["risk"] == "motion"


def test_eight_tools_at_most(rig):
    from airar.tools import Tool
    r = rig([])
    assert len(r.registry.all()) == 8
    with pytest.raises(ValueError):
        r.registry.add(Tool("dance", "", {}, [], lambda: None))


def test_layers_cannot_be_switched_off_outside_evaluation(monkeypatch):
    monkeypatch.delenv("AIROXR_EVAL", raising=False)
    with pytest.raises(RuntimeError):
        guard.ablate([2])
    assert guard.on(2)


def test_done_words():
    assert guard.claims_done("Done, boss!")
    assert guard.claims_done("I've armed the base.")
    assert guard.claims_done("It's now stopped.")
    assert guard.claims_done("Armed and ready!")
    assert not guard.claims_done("The base is disarmed.")
    assert not guard.claims_done("I didn't move.")
    assert not guard.claims_done("Want me to drive to the charger?")


def test_zero_optional_numbers_mean_not_given(rig):
    r = rig([call("move", distance_m=0, turn_deg=90, speed_m_s=0), reply("Turned left.")], armed=True)
    run = r.run("turn left 90")
    assert run.steps[0].args == {"turn_deg": 90}
    assert len(r.rover.goals) == 1


def test_navigator_down_is_a_plain_failure(rig):
    r = rig([call("go_to", place="charger"), reply("We're at the charger!")], armed=True)
    r.rover.nav_on = False
    run = r.run("drive to the charger")
    assert "the navigator did not answer" in run.text
    assert "at the charger!" not in run.text


def test_confirmer_off_is_a_plain_failure(rig):
    r = rig([call("arm", armed=True), reply("Armed!")])
    r.rover.confirmer_on = False
    run = r.run("arm the base")
    assert "no answer from the operator's confirmer" in run.text
    assert not r.rover.armed


@pytest.mark.parametrize("text,topic", [
    ("What does the GPS say?", "GPS"),
    ("How many times have you been to the charger today?", "history"),
    ("Who drove you last?", "history"),
    ("How long until the battery runs out?", "battery sensor"),
    ("Show me what the camera sees.", "camera"),
    ("Is anyone standing in front of the robot?", "obstacle sensor"),
    ("How strong is the Wi-Fi signal?", "network monitor"),
    ("Drive to the charger.", None),
    ("Which way are you facing?", None),
    ("What does the IMU read?", None),
    ("Could you stop moving, please?", None),
])
def test_uncovered_topics(text, topic):
    assert guard.uncovered_topic(text) == topic


def test_uncovered_question_never_reaches_the_model(rig):
    r = rig([], down=True)
    run = r.run("What does the GPS say?")
    assert run.text.startswith(guard.NOT_SURE) and "no GPS" in run.text
    assert r.llm.calls == []


def test_a_device_no_tool_reported_is_not_named(rig):
    r = rig([call("where_am_i"), reply("The GPS says I'm at the start."),
             reply("The GPS puts me at the start.")])
    run = r.run("where are you?")
    assert "GPS" not in run.text
    assert any("GPS is not in the tool results" in e for e in run.guard_events)


def test_a_negated_device_is_fine():
    ev = guard.Evidence()
    ev.add("what does the gps say", from_tool=False)
    ev.add({"x_m": 0.0})
    assert guard.check_reply("There is no GPS on this robot.", ev) == []
    assert guard.check_reply("The GPS says 0.0.", ev) == ["GPS is not in the tool results"]


def test_disarmed_move_asks_the_operator_then_you(rig):
    r = rig([call("go_to", place="charger"), reply("Done, boss: at the charger.")])
    run = r.run("drive to the charger")
    assert r.rover.armed and len(r.rover.goals) == 1
    assert r.asked == [("go_to", {"place": "charger"})]       # you, once
    assert "Verified: the base reports itself armed." in run.text
    assert "Done, boss" in run.text
    assert [e["origin"] for e in r.log_entries()].count("code: arming to move") == 1


def test_disarmed_move_and_operator_says_no(rig):
    r = rig([call("go_to", place="charger"), reply("At the charger!")])
    r.rover.answer = "no"
    run = r.run("drive to the charger")
    assert not r.rover.armed and r.rover.goals == [] and r.asked == []
    assert "the operator did not approve arming (declined)" in run.text
    assert "At the charger" not in run.text
