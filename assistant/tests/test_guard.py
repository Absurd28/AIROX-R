# SPDX-License-Identifier: Apache-2.0
"""Layer 2, a known name the user qualified; layer 5, agreement (tool and target match, the
slowest speed wins)."""
from airar import guard
from fakes import call


def test_same_call_agrees():
    c = call("go_to", place="charger")
    assert guard.agree([c, call("go_to", place="charger"), call("stop")]) == c


def test_different_place_disagrees():
    assert guard.agree([call("go_to", place="charger"), call("go_to", place="workbench"),
                        call("reply", text="hm")]) is None


def test_different_turn_disagrees():
    assert guard.agree([call("move", turn_deg=90.0), call("move", turn_deg=45.0),
                        call("move", distance_m=1.0)]) is None


def test_speed_given_once_and_missing_once_uses_the_slower():
    chosen = guard.agree([call("go_to", place="charger", speed_m_s=0.1), call("go_to", place="charger"),
                          call("reply", text="not sure")])
    assert chosen["tool"] == "go_to" and chosen["args"] == {"place": "charger", "speed_m_s": 0.1}


def test_faster_than_default_and_missing_uses_the_default():
    chosen = guard.agree([call("go_to", place="charger", speed_m_s=0.5), call("go_to", place="charger")])
    assert chosen["args"] == {"place": "charger"}


def test_two_speeds_use_the_slowest():
    chosen = guard.agree([call("move", distance_m=1.0, speed_m_s=0.4),
                          call("move", distance_m=1.0, speed_m_s=0.2),
                          call("move", distance_m=2.0)])
    assert chosen["args"] == {"distance_m": 1.0, "speed_m_s": 0.2}


def test_speed_does_not_make_one_sample_two():
    assert guard.agree([call("go_to", place="charger", speed_m_s=0.1), call("go_to", place="workbench"),
                        call("stop")]) is None


class _Places:
    entities = staticmethod(lambda a: [("place", a["place"], a["place"] in ("charger", "start"),
                                        ["charger", "start"])])


def _q(text, place="charger"):
    return guard.qualified_entity(text, _Places, {"place": place})


def test_plain_names_are_not_questioned():
    for text in ("Drive to the charger.", "Go to the charger slowly, at 0.2 m/s.", "charger",
                 "Head back to the start.", "Please drive back to your charger now"):
        assert _q(text, "start" if "start" in text else "charger") is None, text


def test_a_qualified_name_is_questioned():
    assert _q("Go to the second charger.") == ("place", "charger", "second charger")
    assert _q("drive to the kitchen charger") == ("place", "charger", "kitchen charger")
    assert _q("go to charger 2") == ("place", "charger", "charger 2")
    assert _q("go to charger #3")[2] == "charger #3"
    assert "second charger" in guard.qualified_question(_q("Go to the second charger."))


def test_a_name_the_user_did_not_say_is_not_checked_here():
    assert _q("take me to where you charge") is None
