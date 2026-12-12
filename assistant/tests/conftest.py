# SPDX-License-Identifier: Apache-2.0
"""Shared test helpers: airar on the path, and an in-memory Zenoh session."""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))


def key_matches(expr: str, key: str) -> bool:
    """Zenoh's '*' (one chunk) and '**' (any number), enough for these tests."""
    e, k = expr.split("/"), key.split("/")

    def match(i: int, j: int) -> bool:
        if i == len(e):
            return j == len(k)
        if e[i] == "**":
            return any(match(i + 1, jj) for jj in range(j, len(k) + 1))
        return j < len(k) and (e[i] == "*" or e[i] == k[j]) and match(i + 1, j + 1)

    return match(0, 0)


class _Payload:
    def __init__(self, data: bytes):
        self._data = data

    def to_bytes(self) -> bytes:
        return self._data


class _Sample:
    def __init__(self, key: str, data: bytes):
        self.key_expr = key
        self.payload = _Payload(data)


class FakeSession:
    """Delivers each put synchronously to matching subscribers."""

    def __init__(self):
        self.subs: list[tuple[str, object]] = []
        self.puts: list[tuple[str, bytes]] = []

    def declare_publisher(self, key: str):
        session = self

        class _Pub:
            def put(self, data: bytes) -> None:
                session.put(key, data)

            def undeclare(self) -> None:
                pass

        return _Pub()

    def declare_subscriber(self, expr: str, cb):
        entry = (expr, cb)
        self.subs.append(entry)
        session = self

        class _Sub:
            def undeclare(self) -> None:
                if entry in session.subs:
                    session.subs.remove(entry)

        return _Sub()

    def put(self, key: str, data: bytes) -> None:
        self.puts.append((key, data))
        for expr, cb in list(self.subs):
            if key_matches(expr, key):
                cb(_Sample(key, data))

    def close(self) -> None:
        pass


@pytest.fixture(scope="session")
def store():
    from airar.bus import make_store

    return make_store()


@pytest.fixture
def session():
    return FakeSession()
