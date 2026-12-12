# SPDX-License-Identifier: Apache-2.0
# Adapted from AIRUX's aira/broker.py (MIT, Copyright 2026 Aryan Mitra); see NOTICE.
"""AIRA-R's permission broker: the only path from a proposed tool call to the robot.

- Unknown tools and arguments that fail the tool's schema are rejected.
- Requests outside the envelope are rejected before anything is asked or sent.
- Risk is computed in code (tools.Risk). MOTION runs only after you say yes; OPERATOR runs, and the
  tool itself needs the operator's signed token; READ and SAFE (stop, disarm) run freely.
- Every request, decision and outcome is appended to AIRA-R's action log (JSON lines).

This broker is AIRA-R's own. The base and the navigator have theirs, in C++, and refuse what is
not armed or not inside the envelope whatever AIRA-R decides.
"""
from __future__ import annotations

import json
import math
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

from .tools import CONFIRM, Registry, Risk, ToolError, ToolResult

# confirm(tool_name, args) -> bool: asks the person at the CLI
Confirmer = Callable[[str, dict], bool]


def deny_all(tool: str, args: dict) -> bool:
    return False


@dataclass
class Decision:
    allowed: bool
    reason: str
    risk: Risk | None


class Broker:
    def __init__(self, registry: Registry, log_path: Path, confirm: Confirmer = deny_all):
        self.registry = registry
        self.log_path = log_path
        self.confirm = confirm
        self._lock = threading.Lock()

    def validate(self, tool_name: str, args: dict) -> str | None:
        tool = self.registry.get(tool_name)
        if tool is None:
            return f"unknown tool {tool_name!r}"
        if not isinstance(args, dict):
            return "arguments must be an object"
        extra = set(args) - set(tool.params)
        if extra:
            return f"unexpected arguments {sorted(extra)}"
        missing = [k for k in tool.required if k not in args]
        if missing:
            return f"missing arguments {missing}"
        for k, v in args.items():
            t = tool.params[k].get("type")
            if t == "string" and (not isinstance(v, str) or not v.strip()):
                return f"{k} must be a non-empty string"
            if t == "number" and (isinstance(v, bool) or not isinstance(v, (int, float))
                                  or not math.isfinite(v)):
                return f"{k} must be a number"
            if t == "boolean" and not isinstance(v, bool):
                return f"{k} must be true or false"
        return None

    def decide(self, tool_name: str, args: dict) -> Decision:
        err = self.validate(tool_name, args)
        if err:
            return Decision(False, f"rejected: {err}", None)
        tool = self.registry.get(tool_name)
        assert tool is not None
        try:
            risk = tool.risk_of(args)
            why = tool.limits(args) if tool.limits is not None else None
        except ToolError as exc:  # the envelope could not be read: refuse, never guess it
            return Decision(False, f"rejected: could not check the envelope: {exc}", Risk.MOTION)
        except Exception as exc:
            return Decision(False, f"rejected: could not assess the call: {exc}", Risk.MOTION)
        if why:
            return Decision(False, f"rejected: {why}", risk)
        if risk not in CONFIRM:
            return Decision(True, "auto: no yes needed", risk)
        if self.confirm(tool_name, args):
            return Decision(True, "confirmed by you", risk)
        return Decision(False, "denied: you did not say yes", risk)

    def execute(self, tool_name: str, args: dict, origin: str = "model") -> tuple[Decision, ToolResult]:
        t0 = time.time()
        decision = self.decide(tool_name, args)
        if not decision.allowed:
            result = ToolResult(False, error=decision.reason)
        else:
            tool = self.registry.get(tool_name)
            assert tool is not None
            try:
                result = ToolResult(True, data=tool.handler(**args))
            except ToolError as exc:
                result = ToolResult(False, error=str(exc))
            except Exception as exc:  # report, never hide
                result = ToolResult(False, error=f"{type(exc).__name__}: {exc}")
        self.log({"ts": round(t0, 3), "origin": origin, "tool": tool_name, "args": args,
                  "risk": decision.risk.value if decision.risk else None, "allowed": decision.allowed,
                  "decision": decision.reason, "ok": result.ok, "error": result.error or None,
                  "ms": round((time.time() - t0) * 1000)})
        return decision, result

    def log(self, entry: dict) -> None:
        line = json.dumps(entry, default=str)
        with self._lock:
            self.log_path.parent.mkdir(parents=True, exist_ok=True)
            with self.log_path.open("a", encoding="utf-8") as f:
                f.write(line + "\n")
