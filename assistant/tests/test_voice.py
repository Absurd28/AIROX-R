# SPDX-License-Identifier: Apache-2.0
"""AIRA-R by voice, without speech models: hearing fails safe, stop needs no model, a yes is strict,
and the GPL speech libraries never load into AIRA-R's process."""
import subprocess
import sys
from argparse import Namespace
from pathlib import Path

import pytest

from airar import cli, voice
from airar.agent import AgentRun
from airar.tts import Speaker


@pytest.mark.parametrize("text", ["yes", "Yes.", "Yeah!", "yep", "Go ahead.", "Do it", "Yes, please.",
                                  "Yes, go ahead.", "sure", "Confirmed.", "Yes, boss."])
def test_short_yes_is_yes(text):
    assert voice.is_yes(text)


@pytest.mark.parametrize("text", ["", "no", "No.", "Not yet.", "Yes, but wait.", "yes no", "Yes, stop.",
                                  "Don't.", "Yes, drive to the workbench instead.", "I guess so", "[BLANK_AUDIO]",
                                  "Hold on.", "Yes, cancel that.", "Yesterday."])
def test_anything_else_is_no(text):
    assert not voice.is_yes(text)


@pytest.mark.parametrize("text,heard", [("[BLANK_AUDIO]", False), ("(wind blowing)", False), ("...", False),
                                        ("", False), ("  ", False), ("*music*", False),
                                        ("Drive to the charger.", True), ("Stop.", True)])
def test_non_speech_is_not_heard(text, heard):
    assert voice.heard_speech(text) is heard


def test_verified_lines_are_shown_not_spoken():
    reply = "Arrived at the charger.\nVerified: the navigator reports arrived and odometry agrees."
    assert voice.spoken_text(reply) == "Arrived at the charger."


def test_vocabulary_has_this_robots_places_and_sensors():
    v = voice.vocabulary(["charger", "workbench", "start"], ["imu", "left_wheel"])
    for word in ("charger", "workbench", "start", "imu", "left_wheel", "metres", "stop"):
        assert word in v


@pytest.mark.parametrize("heard,want", [
    ("What's the position of the left-wheel joint?", "What's the position of the left_wheel joint?"),
    ("Read the Left Wheel.", "Read the left_wheel."),
    ("right_wheel please", "right_wheel please"),
    ("Turn left, wheel slowly.", "Turn left, wheel slowly."),       # punctuation between: not the name
    ("the left-wheelbase", "the left-wheelbase"),                   # part of another word: unchanged
])
def test_heard_names_are_spelled_as_the_robot_spells_them(heard, want):
    assert voice.canonical_names(heard, ["left_wheel", "right_wheel", "imu", "charger"]) == want


def test_ears_spell_known_names():
    ears = voice.Ears(FakeSTT(["What's the left wheel reading?"]), names=["left_wheel"])
    assert ears.hear(Path("a.wav")) == ("What's the left_wheel reading?", "")


class FakeSTT:
    def __init__(self, texts):
        self.texts = list(texts)

    def transcribe(self, wav):
        t = self.texts.pop(0)
        if isinstance(t, Exception):
            raise t
        return t


def test_ears_say_why_nothing_was_heard():
    ears = voice.Ears(FakeSTT(["[BLANK_AUDIO]", voice.STTError("speech recognition is unavailable"),
                               "Drive to the charger."]))
    assert ears.hear(Path("a.wav")) == (None, voice.DIDNT_CATCH)
    text, why = ears.hear(Path("b.wav"))
    assert text is None and "typing stop always works" in why
    assert ears.hear(Path("c.wav")) == ("Drive to the charger.", "")


def test_spoken_question_and_strict_answer():
    said = []
    answers = iter(["Yes.", "Yes, but wait.", None])
    c = cli.Console(None, voice=True, say=said.append, next_answer=lambda: next(answers))
    args = {"place": "charger"}
    assert c.confirm("go_to", args) is True
    assert c.confirm("go_to", args) is False      # not a plain yes
    assert c.confirm("go_to", args) is False      # no answer at all
    assert said[0] == "I'd like to drive to the charger. Shall I?"


def test_typed_answers_keep_their_old_rule():
    c = cli.Console(None, next_answer=lambda: "y")
    assert c.confirm("go_to", {"place": "charger"}) is True


def _session(texts, turn, tmp_path):
    files = []
    for i, _ in enumerate(texts):
        f = tmp_path / f"{i}.wav"
        f.write_bytes(b"RIFF")
        files.append(f)
    said, turns = [], []
    console = cli.Console(None, voice=True, say=said.append)
    args = Namespace(voice_file=files, json=False)
    cli._voice_files(args, voice.Ears(FakeSTT(texts)), console, turn, said.append, turns)
    return turns, said


def test_spoken_stop_needs_no_model(tmp_path):
    def turn(text):
        if cli.is_stop(text):
            return AgentRun(text, outcome="stop", text="Stopped: odometry shows the robot standing still.")
        raise AssertionError("the model must not be asked")
    turns, said = _session(["Stop.", "[BLANK_AUDIO]"], turn, tmp_path)
    assert turns[0]["outcome"] == "stop" and turns[0]["stop_latency_s"] >= 0
    assert turns[1]["outcome"] == "not-heard" and said[-1] == voice.DIDNT_CATCH


def test_the_recording_after_a_question_answers_it(tmp_path):
    console_box = {}

    def turn(text):
        ok = console_box["c"].confirm("go_to", {"place": "charger"})
        return AgentRun(text, outcome="reply", text="Driving." if ok else "Okay, I won't.")

    files = []
    for i in range(2):
        f = tmp_path / f"{i}.wav"
        f.write_bytes(b"RIFF")
        files.append(f)
    said, turns = [], []
    console = cli.Console(None, voice=True, say=said.append)
    console_box["c"] = console
    cli._voice_files(Namespace(voice_file=files, json=False),
                     voice.Ears(FakeSTT(["Drive to the charger.", "No."])), console, turn, said.append, turns)
    assert len(turns) == 1 and turns[0]["answer_heard"] == "No." and turns[0]["text"] == "Okay, I won't."


def test_speech_failure_never_raises(tmp_path, monkeypatch):
    monkeypatch.setenv("AIROXR_VOICE_MODELS", str(tmp_path / "none"))
    s = Speaker(out_dir=tmp_path, play=False)
    r = s.say("Hello.")
    assert r["spoken"] is False and "speech" in r["error"]
    s.close()


def test_gpl_speech_libraries_stay_out_of_aira_r():
    code = ("import sys; import airar.cli, airar.voice, airar.tts, airar.agent, airar.tools; "
            "bad = [m for m in sys.modules if m.split('.')[0] in "
            "('phonemizer', 'espeakng_loader', 'kokoro_onnx', 'onnxruntime')]; print(bad)")
    out = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True,
                         cwd=Path(__file__).resolve().parents[1], check=True)
    assert out.stdout.strip() == "[]"
