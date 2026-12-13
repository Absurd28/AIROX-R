# SPDX-License-Identifier: Apache-2.0
"""scripts/airoxr-confirm.py: what it signs, and what it refuses."""
from __future__ import annotations

import importlib.util
import os
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path
from types import SimpleNamespace

import pytest
from nacl.exceptions import BadSignatureError
from nacl.signing import SigningKey, VerifyKey

from airar.bus import Bus

REPO = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("airoxr_confirm", REPO / "scripts" / "airoxr-confirm.py")
confirm = importlib.util.module_from_spec(spec)
spec.loader.exec_module(confirm)

SEED = bytes(range(32))
OTHER = bytes(range(1, 33))
NOW = 1_765_000_000 * 1_000_000_000


def req(action="base/arm", target="base"):
    return SimpleNamespace(id="r1", action=action, target=target, summary="arm the base", origin=2)


def test_yes_signs_exactly_the_request(store, session):
    ok, reason, signed = confirm.decide(req(), "yes", ("base/arm",), SEED, 1, 60, NOW)
    assert ok and reason == "approved" and signed is not None
    token, signature = signed[:-64], signed[-64:]
    VerifyKey(bytes(SigningKey(SEED).verify_key)).verify(token, signature)
    bus = Bus(None, store=store, session=session)
    sc = bus.decode("airoxr_msgs/msg/SignedConfirmation", signed)
    assert sc.token.action == "base/arm" and sc.token.target == "base"
    assert sc.token.key_id == 1
    assert sc.token.expires.sec == NOW // 1_000_000_000 + 60
    # A fresh nonce each time: a token is accepted once only.
    _, _, again = confirm.decide(req(), "yes", ("base/arm",), SEED, 1, 60, NOW)
    assert again[:-64] != token


def test_refusals():
    assert confirm.decide(req(), "no", ("base/arm",), SEED, 1, 60, NOW) == (False, "declined", None)
    assert confirm.decide(req(), None, ("base/arm",), SEED, 1, 60, NOW) == (False, "timeout", None)
    # Not on the allow list: refused even after a yes.
    assert confirm.decide(req("update/flash", "nano"), "yes", ("base/arm",), SEED, 1, 60,
                          NOW) == (False, "not-allowed", None)


def test_rollout_policy_signs_only_the_listed_targets():
    sha = "ab" * 32
    ok, reason, signed = confirm.decide(req("update/install", sha), "yes", ("update/install",),
                                        SEED, 1, 60, NOW, (sha,))
    assert ok and reason == "approved" and signed is not None
    # Another image: refused even after a yes.
    assert confirm.decide(req("update/install", "cd" * 32), "yes", ("update/install",), SEED, 1,
                          60, NOW, (sha,)) == (False, "not-allowed", None)
    # A listed target does not widen the actions.
    assert confirm.decide(req("base/arm", sha), "yes", ("update/install",), SEED, 1, 60, NOW,
                          (sha,)) == (False, "not-allowed", None)


def test_wrong_key_does_not_verify():
    _, _, signed = confirm.decide(req(), "yes", ("base/arm",), OTHER, 1, 60, NOW)
    with pytest.raises(BadSignatureError):
        VerifyKey(bytes(SigningKey(SEED).verify_key)).verify(signed[:-64], signed[-64:])


def test_reply_fits_an_arm_request(store, session):
    bus = Bus(None, store=store, session=session)
    _, _, signed = confirm.decide(req(), "yes", ("base/arm",), SEED, 1, 60, NOW)
    reply = confirm.reply_msg(bus, req(), True, "approved", signed)
    arm = bus.make("airoxr_msgs/msg/ArmRequest", arm=True, confirmation=reply.confirmation)
    raw = bus.encode("airoxr_msgs/msg/ArmRequest", arm)
    # The signed token's bytes survive the trip into an ArmRequest unchanged.
    back = bus.decode("airoxr_msgs/msg/ArmRequest", raw)
    assert bus.encode("airoxr_msgs/msg/SignedConfirmation", back.confirmation) == signed


ZENOHD = Path(os.environ.get("AIROXR_ZENOHD", Path.home() / ".cache/airoxr-zenohd/zenohd"))


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


@pytest.mark.skipif(not ZENOHD.exists(), reason="no zenohd (scripts/get-zenohd.sh)")
@pytest.mark.parametrize("answer,approved", [("yes", True), ("no", False)])
def test_over_the_bus(tmp_path, answer, approved):
    port = free_port()
    loc = f"tcp/127.0.0.1:{port}"
    key = tmp_path / "operator.key"
    key.write_text(SEED.hex() + "\n")
    procs = [subprocess.Popen([str(ZENOHD), "--listen", loc, "--no-multicast-scouting"],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)]
    try:
        time.sleep(1.0)
        procs.append(subprocess.Popen(
            [sys.executable, str(REPO / "scripts" / "airoxr-confirm.py"), "--key", str(key),
             "--key-id", "1", "--connect", loc, "--answer", answer, "--count", "1"],
            stdout=subprocess.PIPE, text=True))
        bus = Bus(loc)
        try:
            bus.subscribe("/confirm/reply", "airoxr_msgs/msg/ConfirmReply")
            time.sleep(1.5)
            bus.publish("/confirm/request", "airoxr_msgs/msg/ConfirmRequest",
                        bus.make("airoxr_msgs/msg/ConfirmRequest", id="r9", action="base/arm",
                                 target="base", summary="test", origin=2))
            got = bus.wait_for("/confirm/reply", lambda m: m.id == "r9", 10.0)
        finally:
            bus.close()
        assert got is not None
        assert got.approved is approved
        assert got.reason == ("approved" if approved else "declined")
        if approved:
            assert got.confirmation.token.action == "base/arm"
    finally:
        for p in procs:
            p.terminate()
            p.wait(timeout=10)
