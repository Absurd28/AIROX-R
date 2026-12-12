# SPDX-License-Identifier: Apache-2.0
"""Core's bus from Python: ROS 2 topics over Zenoh, as rmw_zenoh and Core use them.

A topic's key is "<domain>/<topic>/<pkg>::msg::dds_::<Name>_/<RIHS01 type hash>",
and its payload is the message's CDR. Types come from ROS 2 Lyrical's own
definitions (rosbags) plus AIROX-R's messages in msgs/airoxr_msgs, so the
hashes match what Core's nodes subscribe to.

    bus = Bus("tcp/127.0.0.1:7447")
    bus.subscribe("/odom", "nav_msgs/msg/Odometry")
    sample = bus.latest("/odom")            # Sample(msg, age_s) or None
    bus.publish("/nav/cancel", bus.make("std_msgs/msg/String", data="stop"))
"""
from __future__ import annotations

import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable

import numpy as np
from rosbags.interfaces import Nodetype
from rosbags.typesys import Stores, get_typestore, get_types_from_msg

REPO = Path(__file__).resolve().parents[2]
MSGS = REPO / "msgs" / "airoxr_msgs" / "msg"

_NUMPY = {
    "bool": np.bool_, "byte": np.uint8, "char": np.uint8, "int8": np.int8, "uint8": np.uint8,
    "int16": np.int16, "uint16": np.uint16, "int32": np.int32, "uint32": np.uint32,
    "int64": np.int64, "uint64": np.uint64, "float32": np.float32, "float64": np.float64,
}


def make_store(msgs_dir: Path = MSGS):
    """ROS 2 Lyrical's types plus every airoxr_msgs message."""
    store = get_typestore(Stores.ROS2_LYRICAL)
    types: dict = {}
    for path in sorted(msgs_dir.glob("*.msg")):
        types.update(get_types_from_msg(path.read_text(encoding="utf-8"),
                                        f"airoxr_msgs/msg/{path.stem}"))
    store.register(types)
    return store


def dds_name(typename: str) -> str:
    """"nav_msgs/msg/Odometry" -> "nav_msgs::msg::dds_::Odometry_"."""
    pkg, _, name = typename.split("/")
    return f"{pkg}::msg::dds_::{name}_"


@dataclass
class Sample:
    msg: Any
    age_s: float


class Bus:
    """A Zenoh session speaking Core's (and rmw_zenoh's) topic scheme."""

    def __init__(self, connect: str | None, domain: int = 0, store=None,
                 clock: Callable[[], float] = time.monotonic, session=None):
        self.store = store if store is not None else make_store()
        self.domain = domain
        self.clock = clock
        self._lock = threading.Lock()
        self._latest: dict[str, tuple[Any, float]] = {}
        self._subs: list = []
        self._pubs: dict[str, Any] = {}
        self._types: dict[str, str] = {}
        if session is not None:
            self.session = session
        else:
            import zenoh

            conf = zenoh.Config()
            conf.insert_json5("mode", '"client"')
            conf.insert_json5("connect/endpoints", f'["{connect}"]')
            conf.insert_json5("scouting/multicast/enabled", "false")
            self.session = zenoh.open(conf)

    # ---- keys and messages ----
    def key(self, topic: str, typename: str, domain: str | None = None) -> str:
        t = topic.strip("/")
        d = str(self.domain) if domain is None else domain
        return f"{d}/{t}/{dds_name(typename)}/{self.store.hash_rihs01(typename)}"

    def make(self, typename: str, **fields):
        """A message with every field at its zero value, then the given fields."""
        consts, fdefs = self.store.fielddefs[typename]
        del consts
        values = {name: self._default(node) for name, node in fdefs}
        unknown = set(fields) - set(values)
        if unknown:
            raise ValueError(f"{typename} has no field {sorted(unknown)}")
        values.update(fields)
        return self.store.types[typename](**values)

    def _default(self, node):
        kind, arg = node
        if kind == Nodetype.BASE:
            base = arg[0]
            if base == "string":
                return ""
            if base == "bool":
                return False
            return 0.0 if base.startswith("float") else 0
        if kind == Nodetype.NAME:
            return self.make(arg)
        inner, length = arg
        if inner[0] == Nodetype.BASE and inner[1][0] in _NUMPY:
            n = length if kind == Nodetype.ARRAY else 0
            return np.zeros(n, dtype=_NUMPY[inner[1][0]])
        if kind == Nodetype.ARRAY:
            return [self._default(inner) for _ in range(length)]
        return []

    def encode(self, typename: str, msg) -> bytes:
        return bytes(self.store.serialize_cdr(msg, typename))

    def decode(self, typename: str, payload: bytes):
        return self.store.deserialize_cdr(payload, typename)

    # ---- publish and subscribe ----
    def publish(self, topic: str, typename: str, msg) -> None:
        key = self.key(topic, typename)
        with self._lock:
            pub = self._pubs.get(key)
            if pub is None:
                pub = self.session.declare_publisher(key)
                self._pubs[key] = pub
        pub.put(self.encode(typename, msg))

    def subscribe(self, topic: str, typename: str,
                  callback: Callable[[Any], None] | None = None) -> None:
        """Keep the latest message on topic (any domain); call callback with each."""
        key = self.key(topic, typename, domain="*")
        self._types[topic] = typename

        def on_sample(sample) -> None:
            try:
                msg = self.decode(typename, sample.payload.to_bytes())
            except Exception:  # a malformed sample is dropped, never half-used
                return
            with self._lock:
                self._latest[topic] = (msg, self.clock())
            if callback is not None:
                callback(msg)

        self._subs.append(self.session.declare_subscriber(key, on_sample))

    def latest(self, topic: str) -> Sample | None:
        with self._lock:
            got = self._latest.get(topic)
        if got is None:
            return None
        return Sample(got[0], self.clock() - got[1])

    def wait_for(self, topic: str, predicate: Callable[[Any], bool], timeout_s: float,
                 poll_s: float = 0.02, sleep: Callable[[float], None] = time.sleep):
        """The first latest message on topic that satisfies predicate, or None.
        sleep must advance self.clock (time.sleep for the real clock)."""
        end = self.clock() + timeout_s
        while True:
            s = self.latest(topic)
            if s is not None and predicate(s.msg):
                return s.msg
            if self.clock() >= end:
                return None
            sleep(poll_s)

    def close(self) -> None:
        for s in self._subs:
            s.undeclare()
        for p in self._pubs.values():
            p.undeclare()
        self.session.close()
