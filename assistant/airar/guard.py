# SPDX-License-Identifier: Apache-2.0
# Adapted from AIRUX's aira/guard.py (MIT, Copyright 2026 Aryan Mitra); see NOTICE.
"""Grounding guard (hallucination control) for a robot, enforced in code.

Layer 1  constrained output: JSON-schema grammar (agent.py) + broker validation (broker.py)
Layer 2  entity check: places, sensors and joints a call names must exist now, else AIRA-R asks
Layer 3  facts only from tools: a reply with no successful tool result behind it is replaced
Layer 4  failed lookup means stop: failures and refusals become plain code-written status lines
Layer 5  agreement: motion and arming are sampled 3 times; act only if 2 match
Layer 6  read-back: "done" only after the new state is read back from the robot
Layer 7  reply checker: numbers and quoted names in a reply must appear in the evidence
Layer 8  stale data: a reading older than its limit counts as missing (robot.py)
Layer 9  abstention: "the information is not there" is always said as "I'm not sure"

Every layer is on. ablate() can switch layers off for the evaluation harness only; it refuses
unless AIROXR_EVAL=1 is set, and nothing in AIRA-R calls it.
"""
from __future__ import annotations

import difflib
import json
import os
import re
from dataclasses import dataclass, field

NOT_SURE = "I'm not sure."
COULDNT_VERIFY = "I couldn't verify that"

LAYERS = frozenset(range(1, 10))
_off: frozenset[int] = frozenset()


def ablate(layers) -> frozenset[int]:
    """Switch layers off for an evaluation run. Refused unless AIROXR_EVAL=1."""
    global _off
    wanted = frozenset(int(x) for x in layers)
    unknown = wanted - LAYERS
    if unknown:
        raise ValueError(f"no such grounding layer: {sorted(unknown)} (layers are 1-9)")
    if wanted and os.environ.get("AIROXR_EVAL") != "1":
        raise RuntimeError("grounding layers can only be switched off for evaluation (AIROXR_EVAL=1)")
    _off = wanted
    return _off


def on(layer: int) -> bool:
    return layer not in _off


# ---------------- layer 3: questions no tool can answer ----------------
# Things this robot has no tool for. A question about them can only be answered by guessing, so it
# is answered "I'm not sure" in code before any model sees it (as AIRA does for email or weather).
UNCOVERED = (
    (r"\bbattery|\bcharge level|\bhow much charge|\bpower level", "battery sensor"),
    (r"\bcamera|\bsees?\b|\bvision\b|\bpicture|\bphoto|\bcolou?r\b", "camera"),
    (r"\blidar|\bultrasonic|\bsonar|\bradar|\bobstacles?\b|\banyone\b|\bsomeone\b|\bpeople\b",
     "obstacle sensor"),
    (r"\bgps\b|\blatitude|\blongitude", "GPS"),
    (r"\btemperature|\bhow hot\b|\bhow cold\b|\bthermometer", "temperature sensor"),
    (r"\bwi-?fi\b|\bsignal strength|\bnetwork\b", "network monitor"),
    (r"\bhow many times\b|\bhow often\b|\blast time\b|\bwho (?:drove|used|moved|controlled)\b|"
     r"\byesterday\b|\bearlier\b|\bever been\b|\bso far today\b|\btimes? today\b", "history"),
)
QUESTION = re.compile(r"\?\s*$|^\s*(?:what|how|is|are|was|were|who|when|where|which|does|do|did|can|could|"
                      r"show|tell|read|check)\b", re.I)


def uncovered_topic(command: str) -> str | None:
    """What the command asks about that no AIRA-R tool can see, or None."""
    if not QUESTION.search(command):
        return None
    for pattern, topic in UNCOVERED:
        if re.search(pattern, command, re.I):
            return topic
    return None


def uncovered_reply(topic: str) -> str:
    if topic == "history":
        return f"{NOT_SURE} I keep no record of what the robot did before, so I can't tell."
    return f"{NOT_SURE} This robot has no {topic}, so I can't tell."


# ---------------- layer 2 ----------------

def missing_entities(tool, args: dict) -> list[tuple[str, str, list[str]]]:
    """(kind, value, known names) for everything the call names that does not exist."""
    if tool.entities is None:
        return []
    try:
        triples = tool.entities(args)
    except Exception as exc:  # cannot check -> treat as missing, never act blind
        return [("item", f"{args} ({exc})", [])]
    return [(kind, value, known) for kind, value, ok, known in triples if not ok]


# Words that may stand right before a name the user gave without changing what it names ("drive
# to the charger", "head back to your charger"). Anything else ("the second charger", "the kitchen
# charger") may name something that does not exist, so AIRA-R asks instead of using the nearest
# known name. A number after the name ("charger 2") is treated the same way.
LEAD_OK = frozenset("""the my our your its a an to at by near toward towards back over up down into
    onto from this that go drive head move get return reach navigate come park please now then and
    slowly straight""".split())
TRAIL_NUMBER = re.compile(r"\s*(?:#\s*)?(?:\d+|one|two|three|four|five|six|seven|eight|nine|ten)\b",
                          re.I)


def qualified_entity(text: str, tool, args: dict) -> tuple[str, str, str] | None:
    """(kind, known name, the user's words) when the user's words qualify a name the call uses."""
    if tool.entities is None:
        return None
    try:
        triples = tool.entities(args)
    except Exception:
        return None
    low = text.lower()
    for kind, value, ok, _ in triples:
        if not ok:
            continue
        for m in re.finditer(rf"\b{re.escape(value.lower())}\b", low):
            before = re.findall(r"[a-z0-9']+", low[:m.start()])
            lead = before[-1] if before else ""
            trail = TRAIL_NUMBER.match(low, m.end())
            if (lead and lead not in LEAD_OK) or trail:
                start = low.rfind(lead, 0, m.start()) if lead and lead not in LEAD_OK else m.start()
                end = trail.end() if trail else m.end()
                return kind, value, text[start:end]
    return None


def qualified_question(found: tuple[str, str, str]) -> str:
    kind, value, words = found
    return (f"You said {words!r}, and the only {kind} I know by that name is {value!r}. "
            f"Is that the one you mean?")


def entity_question(missing: list[tuple[str, str, list[str]]]) -> str:
    kind, value, known = missing[0]
    q = f"I couldn't find a {kind} called {value!r}."
    close = difflib.get_close_matches(value.lower(), [k.lower() for k in known], n=1, cutoff=0.6)
    if close:
        return f"{q} Did you mean {close[0]}?"
    if known:
        return f"{q} The {kind}s I know are: {', '.join(known)}. Which one do you mean?"
    return f"{q} Can you tell me exactly which {kind} you mean?"


# ---------------- layer 5 ----------------

# Arguments samples may disagree on: the slowest wins. Everything else (the tool, the place, the
# distance, the angle) must match. A missing speed means the navigator's default,
# apps/navigator's Config::default_speed (keep the two the same).
SPEED_ARG = "speed_m_s"
DEFAULT_SPEED_M_S = 0.3


def normalise_call(call: dict, ignore: frozenset[str] = frozenset()) -> str:
    args = {}
    for k, v in sorted((call.get("args") or {}).items()):
        if k in ignore:
            continue
        if isinstance(v, str):
            v = " ".join(v.lower().split())
        elif isinstance(v, float):
            v = round(v, 2)
        args[k] = v
    return json.dumps({"tool": call.get("tool"), "args": args}, sort_keys=True)


def _speed(call: dict) -> float | None:
    v = (call.get("args") or {}).get(SPEED_ARG)
    return float(v) if isinstance(v, (int, float)) and not isinstance(v, bool) and v > 0 else None


def agree(samples: list[dict], need: int = 2) -> dict | None:
    """The call proposed by at least `need` samples, else None.

    Samples agree when the tool and every argument but the speed match. If their speeds differ,
    the slowest is used, a missing speed counting as the navigator's default."""
    counts: dict[str, list[dict]] = {}
    for s in samples:
        counts.setdefault(normalise_call(s, frozenset({SPEED_ARG})), []).append(s)
    best = max(counts.values(), key=len)
    if len(best) < need:
        return None
    speeds = [_speed(s) for s in best]
    if len(set(speeds)) == 1:
        return best[0]
    slowest = min(DEFAULT_SPEED_M_S if v is None else v for v in speeds)
    args = {k: v for k, v in (best[0].get("args") or {}).items() if k != SPEED_ARG}
    if not (slowest == DEFAULT_SPEED_M_S and None in speeds):
        args[SPEED_ARG] = slowest
    return {**best[0], "args": args}


# ---------------- layer 7 ----------------

NUM_RE = re.compile(r"(?<![\w.])-?\d+(?:\.\d+)?")
QUOTED_RE = re.compile(r"`([^`]{2,80})`")
UNIT_AFTER = re.compile(r"\s*(%|°|degrees?|deg\b|m/s|rad/s|rad\b|m\b|metres?|meters?|cm\b|"
                        r"ms\b|s\b|seconds?|minutes?|Hz\b)", re.I)
NUMBER_WORDS = {"one": 1, "two": 2, "three": 3, "four": 4, "five": 5, "six": 6, "seven": 7, "eight": 8,
                "nine": 9, "ten": 10, "twenty": 20, "thirty": 30, "forty-five": 45, "ninety": 90,
                "hundred": 100, "half": 0.5, "quarter": 0.25}


@dataclass
class Evidence:
    texts: list[str] = field(default_factory=list)
    tool_texts: list[str] = field(default_factory=list)  # tool results only, not the user's words
    list_lengths: set[int] = field(default_factory=set)

    def add(self, obj, from_tool: bool = True) -> None:
        text = obj if isinstance(obj, str) else json.dumps(obj, default=str)
        self.texts.append(text)
        if from_tool:
            self.tool_texts.append(text)
        self._walk(obj)

    def _walk(self, obj) -> None:
        if isinstance(obj, dict):
            for v in obj.values():
                self._walk(v)
        elif isinstance(obj, list):
            self.list_lengths.add(len(obj))
            for v in obj:
                self._walk(v)

    @property
    def blob(self) -> str:
        return "\n".join(self.texts)

    def numbers(self) -> list[float]:
        blob = self.blob
        out = [float(x) for x in NUM_RE.findall(blob)]
        out += [float(NUMBER_WORDS[w]) for w in re.findall(r"[a-z\-]+", blob.lower()) if w in NUMBER_WORDS]
        # a number and its absolute value: "-0.5 m" is "0.5 m back"
        out += [abs(x) for x in out]
        return out + [float(n) for n in self.list_lengths]


def _num_supported(value: str, evidence_nums: list[float], measured: bool) -> bool:
    """Exact match always counts. A rounded match counts only for measurements (number + unit),
    so "0.5 m" may round 0.4712, but "3 places" must match a 3 exactly."""
    v = float(value)
    decimals = len(value.split(".")[1]) if "." in value else 0
    for e in evidence_nums:
        if abs(e - v) < 1e-9:
            return True
        if measured and round(e, decimals) == v:
            return True
    return False


# Devices a reply may name only if a tool result does: "the GPS says..." over odometry is a lie
# even when every number in it is right. A negated mention ("there is no GPS") is fine.
DEVICES = re.compile(r"\b(gps|camera|lidar|ultrasonic|sonar|radar|battery|thermometer|temperature sensor|"
                     r"microphone|compass|gripper|wi-?fi|map)\b", re.I)


def check_reply(reply: str, ev: Evidence) -> list[str]:
    """Claims in the reply that the evidence does not support."""
    problems = []
    tools_blob = "\n".join(ev.tool_texts).lower()
    for sentence in re.split(r"(?<=[.!?])\s+", reply):
        if NEGATION.search(sentence):
            continue
        for m in DEVICES.finditer(sentence):
            if m.group(1).lower() not in tools_blob:
                problems.append(f"{m.group(1)} is not in the tool results")
    nums = ev.numbers()
    for m in NUM_RE.finditer(reply):
        n = m.group(0)
        measured = bool(UNIT_AFTER.match(reply, m.end()))
        if not _num_supported(n, nums, measured):
            problems.append(f"number {n} is not in the tool results")
    blob = ev.blob
    for q in QUOTED_RE.findall(reply):
        if q not in blob:
            problems.append(f"`{q}` is not in the tool results")
    return problems


# ---------------- layers 3, 4, 6: code-written status ----------------

# Actions always claim something; states ("armed", "stopped") only when said as a change
# ("I've armed it", "it's now stopped"), since "the base is disarmed" is a plain reading.
DONE_WORDS = re.compile(
    r"\b(done|arrived|reached|got there|moved|turned|drove|driven|parked|docked|finished|completed|"
    r"there now|at the \w+ now|(?:i(?:'ve| have)?|it(?:'s| is| has)|now|just)\s+(?:been\s+)?"
    r"(?:armed|disarmed|stopped))\b", re.I)
STATE_FIRST = re.compile(r"^\W*(armed|disarmed|stopped)\b", re.I)  # "Armed and ready!"
NEGATION = re.compile(r"(\w+n['’]t\b|\b(?:not|cannot|unable|failed|no|without|never|nothing)\b)", re.I)


def claims_done(text: str) -> bool:
    for sentence in re.split(r"(?<=[.!?])\s+", text):
        if sentence.rstrip().endswith("?"):  # an offer or a question claims nothing
            continue
        if (DONE_WORDS.search(sentence) or STATE_FIRST.search(sentence)) and not NEGATION.search(sentence):
            return True
    return False


_ADV = r"(?:\w+ly )?"
UNAVAILABLE = re.compile(
    rf"\b((?:not|isn't|aren't) {_ADV}(?:available|shown|provided|included|reported|listed|measured|known)|"
    rf"is unavailable|no information|no data (?:on|about|for)|no (?:sensor|reading) for|"
    rf"(?:doesn't|does not|don't|do not|didn't|did not) {_ADV}(?:show|include|report|provide|contain|list|"
    rf"mention|say|measure|have a sensor)|not (?:in|part of) the (?:tool )?(?:results?|output|data)|"
    rf"cannot be determined|can't be determined|couldn't find|could not find|no way to (?:know|tell))\b",
    re.I)


def normalise_abstention(text: str) -> str:
    """Prefix "I'm not sure." to a reply that says the information is not there."""
    t = text.strip()
    if not t or t.lower().startswith("i'm not sure") or not UNAVAILABLE.search(t):
        return text
    return f"{NOT_SURE} {t}"


def status_lines(steps) -> list[str]:
    """Plain, code-written outcome of every non-trivial call in a run."""
    lines = []
    for s in steps:
        r = s.result or {}
        if s.decision.startswith("blocked"):
            continue  # stopped by the guard before running; the question explains it
        if s.decision.startswith("denied"):
            lines.append(f"Not done: {s.tool} needs your yes, and it was not given.")
        elif s.decision.startswith("rejected"):
            lines.append(f"Not done: {s.tool} was refused ({s.decision[10:]}).")
        elif not r.get("ok"):
            lines.append(f"{COULDNT_VERIFY}: {s.tool} failed: {r.get('error', 'unknown error')}")
        elif s.mutating:
            if s.verified:
                lines.append(f"Verified: {s.readback}.")
            else:
                lines.append(f"Not verified: {s.tool} ran but {s.readback or 'its effect could not be checked'}.")
    return lines


def compact(obj, limit: int = 400) -> str:
    """Short human rendering of a tool result for fallback replies."""
    if isinstance(obj, dict):
        parts = []
        for k, v in obj.items():
            if isinstance(v, (dict, list)):
                v = json.dumps(v, default=str)
                v = v if len(v) < 160 else v[:160] + "..."
            parts.append(f"{str(k).replace('_', ' ')}: {v}")
        s = "; ".join(parts)
    else:
        s = str(obj)
    return s if len(s) <= limit else s[:limit] + "..."
