# SPDX-License-Identifier: Apache-2.0
"""Fleet tests: fake robots that speak the update protocol on an in-memory bus.

FakeRobot answers like apps/common/updater.hpp and base_controller: it checks
the operator's signed token for exactly the image (as the broker does), takes
the chunks, verifies the SHA-256, says "rebooting", and after a simulated
restart comes back with the new version confirmed, or (a bad image) with the
old one, or not at all. It publishes /base/state twice a second. The
operator's confirmer is the real decide() from scripts/airoxr-confirm.py.
"""
from __future__ import annotations

import hashlib
import importlib.util
import sys
from pathlib import Path

import numpy as np
import pytest
from nacl.exceptions import BadSignatureError
from nacl.signing import SigningKey, VerifyKey

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "fleet"))
sys.path.insert(0, str(REPO / "assistant"))


def _load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


_assistant = _load("assistant_conftest", REPO / "assistant" / "tests" / "conftest.py")
confirm = _load("airoxr_confirm", REPO / "scripts" / "airoxr-confirm.py")
FakeSession = _assistant.FakeSession

from airar.bus import Bus, make_store  # noqa: E402

OPERATOR_SEED = bytes(range(32))
FORGER_SEED = bytes(range(100, 132))
NS = 1_000_000_000


class FakeClock:
    def __init__(self):
        self.t = 1000.0
        self.ticks: list = []

    def __call__(self) -> float:
        return self.t

    def sleep(self, s: float) -> None:
        self.t += s
        for tick in self.ticks:
            tick()


class FakeRobot:
    """One robot on its own in-memory router."""

    def __init__(self, store, clock: FakeClock, *, version: str = "1.0.0", bad: set | None = None,
                 silent_after_restart: bool = False, health_event_after: float | None = None,
                 answers: bool = True):
        self.session = FakeSession()
        self.bus = Bus(None, store=store, session=self.session, clock=clock)
        self.clock = clock
        self.version = version
        self.confirmed = True
        self.bad = bad or set()            # versions whose self-test fails
        self.silent = silent_after_restart
        self.health_event_after = health_event_after
        self.answers = answers
        self.state, self.received, self.detail = "idle", 0, ""
        self.size, self.sha, self.buf = 0, b"", bytearray()
        self.new_version = ""
        self.restart_at: float | None = None
        self.confirmed_at: float | None = None
        self.last_event = ""
        self.begins = 0
        self.next_status = clock() + 1.0
        self.next_base = clock()
        self.verify = VerifyKey(bytes(SigningKey(OPERATOR_SEED).verify_key))
        self.images: dict[str, str] = {}   # sha256 hex -> version (what an image "is")
        self.bus.subscribe("/update/begin", "airoxr_msgs/msg/UpdateBegin", self.on_begin)
        self.bus.subscribe("/update/chunk", "airoxr_msgs/msg/UpdateChunk", self.on_chunk)
        clock.ticks.append(self.tick)

    def status(self) -> None:
        if not self.answers:
            return
        self.bus.publish("/update/status", "airoxr_msgs/msg/UpdateStatus",
                         self.bus.make("airoxr_msgs/msg/UpdateStatus", state=self.state,
                                       received=self.received, detail=self.detail,
                                       version=self.version, confirmed=self.confirmed))

    def base(self) -> None:
        if not self.answers or self.restart_at is not None:
            return
        self.bus.publish("/base/state", "airoxr_msgs/msg/BaseState",
                         self.bus.make("airoxr_msgs/msg/BaseState", devices_ready=True,
                                       max_linear=0.5, max_angular=1.0,
                                       last_event=self.last_event))

    def on_begin(self, m) -> None:
        self.begins += 1
        sha = bytes(m.sha256).hex()
        token = m.confirmation.token
        self.received, self.detail = 0, ""
        if not token.action:
            self.state, self.detail = "refused", "needs-token"
        else:
            raw = self.bus.encode("airoxr_msgs/msg/ConfirmationToken", token)
            try:
                self.verify.verify(raw, bytes(m.confirmation.signature))
                ok = (token.action == "update/install" and token.target == sha
                      and token.expires.sec * NS > self.clock() * NS - 10 * NS)
            except BadSignatureError:
                ok = False
            self.state, self.detail = ("receiving", "") if ok else ("refused", "bad-token")
        if self.state == "receiving":
            self.size, self.sha, self.buf = int(m.size), sha, bytearray()
        self.status()

    def on_chunk(self, m) -> None:
        if self.state != "receiving" or int(m.offset) != self.received:
            return
        self.buf += bytes(m.data)
        self.received = len(self.buf)
        if self.received == self.size:
            if hashlib.sha256(self.buf).hexdigest() != self.sha:
                self.state, self.detail = "failed", "hash-mismatch"
            else:
                self.state = "rebooting"
                self.new_version = self.images.get(self.sha, "?")
                self.restart_at = self.clock() + 3.0
        self.status()

    def tick(self) -> None:
        now = self.clock()
        if self.restart_at is not None and now >= self.restart_at:
            self.restart_at = None
            self.state, self.received, self.detail = "idle", 0, ""
            if self.silent:
                self.answers = False
            elif self.new_version not in self.bad:
                self.version, self.confirmed = self.new_version, True
                self.confirmed_at = now
            # a bad image: the bootloader puts the old one back, still confirmed
            self.status()
        if self.health_event_after is not None and self.confirmed_at is not None and \
                now >= self.confirmed_at + self.health_event_after:
            self.last_event = "health/watchdog:base/control"
        if now >= self.next_status:
            self.next_status = now + 1.0
            self.status()
        if now >= self.next_base:
            self.next_base = now + 0.5
            self.base()


class FakeConfirmer:
    """The operator's confirmer on the fleet's router, with the real decide()."""

    def __init__(self, store, answer: str | None = "yes", targets: tuple | None = None,
                 seed: bytes = OPERATOR_SEED):
        self.session = FakeSession()
        self.bus = Bus(None, store=store, session=self.session)
        self.answer = answer
        self.targets = targets
        self.seed = seed
        self.asked: list = []
        self.bus.subscribe("/confirm/request", "airoxr_msgs/msg/ConfirmRequest", self.on_request)

    def on_request(self, req) -> None:
        self.asked.append((req.action, req.target, req.summary))
        if self.answer is None:
            return  # nobody answers
        ok, reason, signed = confirm.decide(req, self.answer, ("update/install",), self.seed, 1,
                                            600, int(1000.0 * NS) + 10_000 * NS, self.targets)
        self.bus.publish("/confirm/reply", "airoxr_msgs/msg/ConfirmReply",
                         confirm.reply_msg(self.bus, req, ok, reason, signed))


@pytest.fixture(scope="session")
def store():
    return make_store()


@pytest.fixture
def clock():
    return FakeClock()


def as_u8(data: bytes):
    return np.frombuffer(data, dtype=np.uint8)
