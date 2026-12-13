# SPDX-License-Identifier: Apache-2.0
"""One robot as the fleet server sees it: its own router, its update node, its base.

Each robot keeps its own Zenoh router; the server opens one session per robot
(airar.bus) and uses the robot's ordinary topics, so nothing is renamed:

    /update/begin, /update/chunk   out   the install (apps/common/updater.hpp's protocol)
    /update/status                 in    state, received, version, confirmed
    /base/state                    in    devices_ready, last_event (health)
"""
from __future__ import annotations

import threading
import time
from dataclasses import dataclass, field
from typing import Any, Callable

import numpy as np

from .release import Image

CHUNK = 512
ACK_TIMEOUT_S = 2.0
MAX_RESENDS = 20
TERMINAL = ("rebooting", "failed", "refused")


@dataclass
class RobotConfig:
    name: str
    kind: str       # "linux" or "nano": which image of a release it takes
    locator: str
    stage: int


@dataclass
class Status:
    state: str
    received: int
    detail: str
    version: str
    confirmed: bool
    n: int  # how many statuses had been heard when this one came


@dataclass
class InstallResult:
    ok: bool
    why: str = ""          # refused:<reason>, failed:<detail>, no-status, no-ack, ...
    seconds: float = 0.0
    resends: int = 0
    after: int = 0         # the status count once it said "rebooting"


@dataclass
class Outcome:
    result: str            # "confirmed", "rolled-back", "no-confirm"
    version: str = ""
    seconds: float = 0.0


@dataclass
class Health:
    ok: bool
    why: str = ""
    samples: int = 0
    events: list[str] = field(default_factory=list)


class BusRobot:
    """A robot reached through bus (an airar.bus.Bus on the robot's router)."""

    def __init__(self, config: RobotConfig, bus, clock: Callable[[], float] = time.monotonic,
                 sleep: Callable[[float], None] = time.sleep):
        self.config = config
        self.bus = bus
        self.clock = clock
        self.sleep = sleep
        self._lock = threading.Lock()
        self._status: Status | None = None
        self._n = 0
        self._base: tuple[Any, float] | None = None
        bus.subscribe("/update/status", "airoxr_msgs/msg/UpdateStatus", self._on_status)
        bus.subscribe("/base/state", "airoxr_msgs/msg/BaseState", self._on_base)

    @property
    def name(self) -> str:
        return self.config.name

    def _on_status(self, m) -> None:
        with self._lock:
            self._n += 1
            self._status = Status(m.state, int(m.received), m.detail, m.version,
                                  bool(m.confirmed), self._n)

    def _on_base(self, m) -> None:
        with self._lock:
            self._base = (m, self.clock())

    def status(self) -> Status | None:
        with self._lock:
            return self._status

    def wait_status(self, pred: Callable[[Status], bool], timeout_s: float,
                    after: int = 0, poll_s: float = 0.002) -> Status | None:
        """The first status heard after status number `after` that satisfies pred."""
        end = self.clock() + timeout_s
        seen = after
        while True:
            s = self.status()
            if s is not None and s.n > seen:
                seen = s.n
                if pred(s):
                    return s
            if self.clock() >= end:
                return None
            self.sleep(poll_s)

    def current(self, timeout_s: float = 5.0) -> Status | None:
        """A status heard now (the update node sends one a second)."""
        s = self.status()
        return self.wait_status(lambda _: True, timeout_s, after=s.n if s else 0)

    # ---- install --------------------------------------------------------
    def install(self, image: Image, confirmation) -> InstallResult:
        """Send /update/begin with the confirmation, then the image, each chunk
        acknowledged. ok: the robot verified it and restarts into it."""
        t0 = self.clock()
        data = image.data()
        begin = self.bus.make("airoxr_msgs/msg/UpdateBegin", size=len(data),
                              sha256=np.frombuffer(bytes.fromhex(image.sha256), dtype=np.uint8),
                              confirmation=confirmation)
        mark = self.status().n if self.status() else 0
        self.bus.publish("/update/begin", "airoxr_msgs/msg/UpdateBegin", begin)
        s = self.wait_status(lambda m: m.state in ("receiving",) + TERMINAL, 10.0, after=mark)
        if s is None:
            return InstallResult(False, "no-status", self.clock() - t0)
        if s.state == "refused":
            return InstallResult(False, f"refused:{s.detail}", self.clock() - t0)
        if s.state != "receiving":
            return InstallResult(False, f"{s.state}:{s.detail}", self.clock() - t0)
        off = 0
        resends = 0
        while off < len(data):
            piece = data[off:off + CHUNK]
            want = off + len(piece)
            chunk = self.bus.make("airoxr_msgs/msg/UpdateChunk", offset=off,
                                  data=np.frombuffer(piece, dtype=np.uint8))
            self.bus.publish("/update/chunk", "airoxr_msgs/msg/UpdateChunk", chunk)
            got = self.wait_status(lambda m, w=want: m.received >= w or m.state in TERMINAL,
                                   ACK_TIMEOUT_S, after=s.n)
            if got is None:
                resends += 1
                if resends > MAX_RESENDS:
                    return InstallResult(False, f"no-ack:{off}", self.clock() - t0, resends)
                latest = self.status()
                off = min(latest.received if latest else off, off)
                continue
            s = got
            if s.state in ("failed", "refused"):
                return InstallResult(False, f"{s.state}:{s.detail}", self.clock() - t0, resends)
            off = max(s.received, want)
            if s.state == "rebooting":
                break
        if s.state != "rebooting":
            got = self.wait_status(lambda m: m.state in TERMINAL, 30.0, after=s.n)
            if got is None or got.state != "rebooting":
                why = f"{got.state}:{got.detail}" if got else "no-verdict"
                return InstallResult(False, why, self.clock() - t0, resends)
            s = got
        return InstallResult(True, "", self.clock() - t0, resends, s.n)

    def outcome(self, old: str, new: str, after: int, timeout_s: float) -> Outcome:
        """After a restart into the new image: is it running and confirmed, or
        is the old one back? Before the restart the node says "rebooting"; the
        first status after it that is not "rebooting" is the new start's."""
        t0 = self.clock()
        s = self.wait_status(
            lambda m: m.state != "rebooting" and (m.version != new or m.confirmed),
            timeout_s, after=after)
        if s is None:
            return Outcome("no-confirm", "", self.clock() - t0)
        if s.version == new and s.confirmed:
            return Outcome("confirmed", s.version, self.clock() - t0)
        if s.version == old:
            return Outcome("rolled-back", s.version, self.clock() - t0)
        return Outcome("no-confirm", s.version, self.clock() - t0)

    # ---- health ------------------------------------------------------------
    def soak(self, version: str, seconds: float, stale_s: float = 3.0,
             first_s: float = 30.0) -> Health:
        """Watch for seconds, from the base's first report after a restart (it
        has first_s to make one): the base reports often enough, its devices
        are ready, nothing new from the health checks, and the update node
        still reports version confirmed."""
        start = self.clock()
        end = None
        first = None
        samples = 0
        events: list[str] = []
        status_mark = self.status().n if self.status() else 0
        while end is None or self.clock() < end:
            with self._lock:
                base = self._base
            if base is None or base[1] < start:
                if self.clock() > start + first_s:
                    return Health(False, "no-base-state", samples, events)
                self.sleep(0.25)
                continue
            if end is None:
                end = self.clock() + seconds
            if self.clock() - base[1] > stale_s:
                return Health(False, "base-state-stale", samples, events)
            m = base[0]
            samples += 1
            if not m.devices_ready:
                return Health(False, "devices-not-ready", samples, events)
            if first is None:
                first = m.last_event
            elif m.last_event != first and m.last_event not in events:
                events.append(m.last_event)
                if m.last_event.startswith("health/"):
                    return Health(False, f"event:{m.last_event}", samples, events)
            st = self.status()
            if st is not None and st.n > status_mark and (st.version != version or not st.confirmed):
                return Health(False, f"update-status:{st.version}:{st.confirmed}", samples, events)
            self.sleep(0.25)
        st = self.status()
        if st is None or st.n <= status_mark:
            return Health(False, "update-status-stale", samples, events)
        return Health(True, "", samples, events)
