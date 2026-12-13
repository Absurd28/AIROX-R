#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The operator's confirmer: answers AIRA-R's requests to do something that needs a person.

Runs on the operator's computer, which holds the operator key; the robot and
the assistant never see the key. For each request on /confirm/request it shows
the summary and asks the operator. If the operator says yes, and the action is
one this confirmer is allowed to sign, it signs a one-time token for exactly
that action and target (scripts/airoxr-token.py's format, valid --ttl seconds)
and replies on /confirm/reply. Anything else gets a refusal: "declined",
"timeout" (no answer within --prompt-timeout) or "not-allowed".

  airoxr-confirm.py --key operator.key --key-id 1 [--connect tcp/127.0.0.1:7447]
                    [--allow base/arm ...] [--target T ...] [--ttl 60]
                    [--prompt-timeout 30] [--answer yes|no] [--count N]

--target limits signing to those targets (repeatable): for a fleet rollout,
"--allow update/install --target <SHA-256> ..." signs installs of exactly the
release's images and nothing else, however often the fleet server asks.

--answer answers every request without asking (tests only). --count stops
after N requests. Needs PyNaCl, eclipse-zenoh and rosbags.
"""
from __future__ import annotations

import argparse
import importlib.util
import queue
import secrets
import select
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "assistant"))
from airar.bus import Bus  # noqa: E402

NS_PER_SECOND = 1_000_000_000
DEFAULT_ALLOW = ("base/arm",)


def _token_module():
    spec = importlib.util.spec_from_file_location("airoxr_token", REPO / "scripts" / "airoxr-token.py")
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


TOKEN = _token_module()


def decide(request, answer: str | None, allowed: tuple[str, ...], seed: bytes, key_id: int,
           ttl_s: float, now_ns: int,
           targets: tuple[str, ...] | None = None) -> tuple[bool, str, bytes | None]:
    """(approved, reason, SignedConfirmation CDR or None) for one request.

    answer is "yes", "no", or None (no answer in time). A token is signed only
    for an allowed action (and, if targets is given, one of those targets),
    after a yes, for exactly the requested action and target.
    """
    if request.action not in allowed:
        return False, "not-allowed", None
    if targets is not None and request.target not in targets:
        return False, "not-allowed", None
    if answer is None:
        return False, "timeout", None
    if answer != "yes":
        return False, "declined", None
    signed = TOKEN.sign_token(seed, request.action, request.target, secrets.token_bytes(16),
                              now_ns + int(ttl_s * NS_PER_SECOND), key_id)
    return True, "approved", signed


def ask(request, timeout_s: float) -> str | None:
    """Ask the person at this console. "yes", "no", or None on timeout."""
    print(f"\nairoxr-confirm: {request.summary}")
    print(f"airoxr-confirm: action {request.action} on {request.target}. Allow? [y/N] ",
          end="", flush=True)
    ready, _, _ = select.select([sys.stdin], [], [], timeout_s)
    if not ready:
        print("(no answer)")
        return None
    line = sys.stdin.readline().strip().lower()
    return "yes" if line in ("y", "yes") else "no"


def reply_msg(bus: Bus, request, approved: bool, reason: str, signed: bytes | None):
    confirmation = (bus.decode("airoxr_msgs/msg/SignedConfirmation", signed) if signed
                    else bus.make("airoxr_msgs/msg/SignedConfirmation"))
    return bus.make("airoxr_msgs/msg/ConfirmReply", id=request.id, approved=approved,
                    reason=reason, confirmation=confirmation)


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--key", type=Path, required=True, help="the operator key (32-byte seed, hex)")
    p.add_argument("--key-id", type=int, required=True)
    p.add_argument("--connect", default="tcp/127.0.0.1:7447")
    p.add_argument("--allow", action="append", help="an action this confirmer may sign "
                   f"(repeatable; default: {', '.join(DEFAULT_ALLOW)})")
    p.add_argument("--target", action="append", help="a target this confirmer may sign "
                   "(repeatable; default: any)")
    p.add_argument("--ttl", type=float, default=60.0)
    p.add_argument("--prompt-timeout", type=float, default=30.0)
    p.add_argument("--answer", choices=("yes", "no"), help="answer every request (tests only)")
    p.add_argument("--count", type=int, default=0, help="stop after N requests (0: never)")
    args = p.parse_args(argv)
    allowed = tuple(args.allow) if args.allow else DEFAULT_ALLOW
    targets = tuple(args.target) if args.target else None
    seed = TOKEN.read_seed(args.key)

    bus = Bus(args.connect)
    requests: queue.Queue = queue.Queue()
    bus.subscribe("/confirm/request", "airoxr_msgs/msg/ConfirmRequest", requests.put)
    only = f" for {len(targets)} target(s) only" if targets else ""
    print(f"airoxr-confirm: ready on {args.connect}; may sign {', '.join(allowed)}{only}",
          flush=True)
    handled = 0
    try:
        while args.count == 0 or handled < args.count:
            try:
                req = requests.get(timeout=0.5)
            except queue.Empty:
                continue
            answer = args.answer if args.answer else ask(req, args.prompt_timeout)
            approved, reason, signed = decide(req, answer, allowed, seed, args.key_id, args.ttl,
                                              time.time_ns(), targets)
            bus.publish("/confirm/reply", "airoxr_msgs/msg/ConfirmReply",
                        reply_msg(bus, req, approved, reason, signed))
            print(f"airoxr-confirm: {req.id} {req.action} {req.target}: {reason}", flush=True)
            handled += 1
    except KeyboardInterrupt:
        pass
    finally:
        time.sleep(0.2)  # let the last reply leave
        bus.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
