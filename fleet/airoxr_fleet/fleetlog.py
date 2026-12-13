# SPDX-License-Identifier: Apache-2.0
"""The fleet action log: one JSON object per line, each chained to the one before.

Every entry carries "prev" (the previous entry's hash, 64 zeros for the
first) and "hash" (SHA-256 of the entry's canonical JSON without "hash"), so
an entry changed, removed or put in another order breaks the chain from there
on. Like a robot's action log, it shows what happened; it does not stop
anyone from rewriting the whole file, which needs keeping a copy elsewhere.
"""
from __future__ import annotations

import hashlib
import json
import os
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any

ZERO = "0" * 64


def _digest(entry: dict) -> str:
    body = {k: v for k, v in entry.items() if k != "hash"}
    text = json.dumps(body, sort_keys=True, separators=(",", ":"), ensure_ascii=True)
    return hashlib.sha256(text.encode("ascii")).hexdigest()


@dataclass
class Check:
    ok: bool
    entries: int
    bad_line: int | None = None  # 1-based
    why: str = ""


class FleetLog:
    """Append-only. Opening an existing log checks it first and refuses a broken one."""

    def __init__(self, path: Path, clock=time.time, echo=None):
        self.path = Path(path)
        self.clock = clock
        self.echo = echo
        self.prev = ZERO
        self.seq = 0
        if self.path.exists():
            check = verify(self.path)
            if not check.ok:
                raise ValueError(f"{self.path}: line {check.bad_line}: {check.why}; "
                                 "move it aside to begin a new log")
            for line in self.path.read_text(encoding="ascii").splitlines():
                e = json.loads(line)
                self.prev, self.seq = e["hash"], e["seq"] + 1
        else:
            self.path.parent.mkdir(parents=True, exist_ok=True)

    def append(self, event: str, robot: str | None = None, **detail: Any) -> dict:
        entry = {"seq": self.seq, "time": round(self.clock(), 3), "event": event,
                 "robot": robot, "detail": detail, "prev": self.prev}
        entry["hash"] = _digest(entry)
        line = json.dumps(entry, sort_keys=True, separators=(",", ":"), ensure_ascii=True)
        with open(self.path, "a", encoding="ascii") as f:
            f.write(line + "\n")
            f.flush()
            os.fsync(f.fileno())
        self.prev, self.seq = entry["hash"], self.seq + 1
        if self.echo is not None:
            where = f" {robot}" if robot else ""
            extra = " ".join(f"{k}={v}" for k, v in detail.items())
            self.echo(f"fleet log: {event}{where} {extra}".rstrip())
        return entry

    def entries(self) -> list[dict]:
        return [json.loads(line) for line in self.path.read_text(encoding="ascii").splitlines()]


def verify(path: Path) -> Check:
    """Check every entry's hash and its link to the one before."""
    prev = ZERO
    n = 0
    try:
        lines = Path(path).read_bytes().decode("ascii").splitlines()
    except (OSError, UnicodeDecodeError) as e:
        return Check(False, 0, 1, f"unreadable: {e}")
    for i, line in enumerate(lines, 1):
        try:
            e = json.loads(line)
        except json.JSONDecodeError:
            return Check(False, n, i, "not JSON")
        if not isinstance(e, dict) or "hash" not in e:
            return Check(False, n, i, "not an entry")
        if e.get("prev") != prev:
            return Check(False, n, i, "does not follow the entry before")
        if e.get("seq") != n:
            return Check(False, n, i, "out of sequence")
        if _digest(e) != e["hash"]:
            return Check(False, n, i, "hash does not match")
        prev = e["hash"]
        n += 1
    return Check(True, n)
