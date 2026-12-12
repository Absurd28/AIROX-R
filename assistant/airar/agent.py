# SPDX-License-Identifier: Apache-2.0
# Adapted from AIRUX's aira/agents.py (MIT, Copyright 2026 Aryan Mitra); see NOTICE.
"""AIRA-R's robot agent: one system prompt, eight tools, one small local model.

Each step is one JSON object constrained by a schema built from the tools (layer 1). A proposed
call then passes the guard in this order: entity check (2) -> envelope and risk (broker) ->
agreement for motion and arming (5) -> your yes (broker) -> the robot -> read-back (6). The final
reply goes through facts-only (3), failure lines (4), the reply checker (7) and abstention (9).
The model only proposes; it never closes a control loop.
"""
from __future__ import annotations

import datetime as dt
import json
from dataclasses import dataclass, field

from . import guard
from .broker import Broker
from .llm import LLM, LLMError
from .tools import NOT_ARMED, SAMPLED, Registry, ToolResult

PERSONA = (
    "You are AIRA-R, the robot side of AIRA (Adaptive Intelligent Research Assistant), running on "
    "an AIROX-R robot: a small wheeled rover. You are warm and a little funny, and you call the "
    "user Aryan or boss now and then; while the robot is working you are brief. You never guess: "
    "anything about the robot (where it is, whether it is armed, what a sensor reads, which places "
    "exist) comes only from a tool result. \"I'm not sure\" is a correct answer when the tools do "
    "not show the answer. The robot has no battery sensor, camera, arm, gripper or map.")

RULES = """Rules:
- Answer with one JSON object: {"tool": <name>, "args": {...}}.
- Use a tool to act or to look something up. After a tool result, call another tool or finish.
- To drive somewhere named, use go_to with the place name. To drive a distance or turn, use move.
  If the base is not armed, use arm with armed true first; the operator approves it, not you.
- If the user says stop, halt or freeze, use stop at once.
- Examples: "go 2 metres forward" -> {"tool": "move", "args": {"distance_m": 2}};
  "reverse 1 metre" -> {"tool": "move", "args": {"distance_m": -1}};
  "turn right 30 degrees" -> {"tool": "move", "args": {"turn_deg": -30}};
  "what sensors are there?" -> {"tool": "sensors", "args": {}};
  "arm the robot" -> {"tool": "arm", "args": {"armed": true}}.
- Finish with {"tool": "reply", "args": {"text": ...}}: a short answer using only values that
  appear in the tool results, with the same units. If the results do not answer the question,
  reply "I'm not sure" and say what you could not find.
- If the request is unclear, a needed detail is missing, or a place, sensor or joint does not
  exist, use {"tool": "ask_user", "args": {"question": ...}} instead of guessing.
- Never say the robot arrived, moved, turned or armed unless a tool result says it was verified.
- If a tool fails or is refused, say so plainly in the reply. Do not retry the same call.
- Jokes never carry facts."""

META = {
    "reply": {"type": "object", "properties": {"text": {"type": "string"}}, "required": ["text"],
              "additionalProperties": False},
    "ask_user": {"type": "object", "properties": {"question": {"type": "string"}},
                 "required": ["question"], "additionalProperties": False},
}
REPLY_ONLY = {"type": "object", "properties": {"tool": {"const": "reply"}, "args": META["reply"]},
              "required": ["tool", "args"], "additionalProperties": False}
AGREEMENT_SAMPLES = 3


@dataclass
class Step:
    tool: str
    args: dict
    decision: str = ""
    result: dict | None = None
    mutating: bool = False
    verified: bool = False
    readback: str = ""


@dataclass
class AgentRun:
    task: str
    steps: list[Step] = field(default_factory=list)
    outcome: str = ""        # "reply", "ask", "error", "step_limit", "stop"
    text: str = ""
    guard_events: list[str] = field(default_factory=list)

    @property
    def tool_calls(self) -> list[Step]:
        return [s for s in self.steps if s.tool not in META]

    def to_dict(self) -> dict:
        return {"task": self.task, "outcome": self.outcome, "text": self.text,
                "steps": [s.__dict__ for s in self.steps], "guard_events": self.guard_events}


class RobotAgent:
    def __init__(self, registry: Registry, llm: LLM, broker: Broker, max_steps: int = 5):
        self.registry, self.llm, self.broker, self.max_steps = registry, llm, broker, max_steps
        self.tools = registry.all()
        assert len(self.tools) <= 8, f"the robot agent has {len(self.tools)} tools"
        self.schema = self._schema()
        self.system_prompt = self._prompt()

    def _schema(self) -> dict:
        options = [{"type": "object",
                    "properties": {"tool": {"const": t.name}, "args": t.args_schema()},
                    "required": ["tool", "args"], "additionalProperties": False} for t in self.tools]
        options += [{"type": "object", "properties": {"tool": {"const": n}, "args": s},
                     "required": ["tool", "args"], "additionalProperties": False} for n, s in META.items()]
        return {"oneOf": options}

    def _prompt(self) -> str:
        tools = "\n".join("- " + t.signature() for t in self.tools)
        return f"{PERSONA}\n\nTools:\n{tools}\n- reply(text)\n- ask_user(question)\n\n{RULES}"

    def propose(self, messages: list[dict], seed: int | None = None, temperature: float = 0.0,
                schema: dict | None = None) -> dict:
        """One constrained model step (no execution)."""
        c = self.llm.chat(messages, (schema or self.schema) if guard.on(1) else None,
                          temperature=temperature, max_tokens=400, seed=seed)
        if c.data is not None:
            return c.data
        return parse_free_step(c.content)  # evaluation only: layer 1 off

    def first_messages(self, task: str, now: dt.datetime | None = None) -> list[dict]:
        now = now or dt.datetime.now()
        return [{"role": "system", "content": self.system_prompt},
                {"role": "user", "content": f"[{now:%A %H:%M}] {task}"}]

    # ------------------------------------------------------------------ run
    def run(self, task: str) -> AgentRun:
        out = AgentRun(task)
        # layer 3: a question about something no tool can see is answered in code, not guessed
        topic = guard.uncovered_topic(task) if guard.on(3) else None
        if topic:
            out.outcome, out.text = "reply", guard.uncovered_reply(topic)
            out.guard_events.append(f"L3 uncovered topic: {topic}")
            return out
        messages = self.first_messages(task)
        evidence = guard.Evidence()
        evidence.add(task, from_tool=False)
        arming_tried = False
        try:
            for _ in range(self.max_steps):
                step = self.propose(messages)
                tool, args = step.get("tool", ""), step.get("args") or {}
                if tool == "ask_user":
                    out.steps.append(Step(tool, args))
                    return self._ask(out, args.get("question", ""))
                if tool == "reply":
                    out.steps.append(Step(tool, args))
                    return self._finish(out, messages, args.get("text", ""), evidence)

                t = self.registry.get(tool)
                if t is not None and isinstance(args, dict):
                    args = t.normalise(args)
                if t is not None and self.broker.validate(tool, args) is None:
                    # layer 2: everything the call names must exist now
                    missing = guard.missing_entities(t, args) if guard.on(2) else []
                    if missing:
                        out.steps.append(Step(tool, args, "blocked: missing " + ", ".join(
                            f"{k} {v}" for k, v, _ in missing)))
                        out.guard_events.append(f"L2 blocked {tool}: missing {[(k, v) for k, v, _ in missing]}")
                        return self._ask(out, guard.entity_question(missing))
                    # ... and be what you named, not a near one ("the second charger")
                    found = guard.qualified_entity(task, t, args) if guard.on(2) else None
                    if found:
                        out.steps.append(Step(tool, args, f"blocked: you said {found[2]!r}"))
                        out.guard_events.append(f"L2 blocked {tool}: {found[2]!r} is not {found[1]!r}")
                        return self._ask(out, guard.qualified_question(found))
                    # layer 5: motion and arming are sampled; act only if 2 of 3 agree
                    if t.risk_of(args) in SAMPLED and guard.on(5):
                        samples = [step] + [self.propose(messages, seed=1000 + i, temperature=0.7)
                                            for i in range(AGREEMENT_SAMPLES - 1)]
                        chosen = guard.agree(samples)
                        out.guard_events.append(f"L5 samples {[guard.normalise_call(s) for s in samples]}")
                        if chosen is None or chosen.get("tool") != tool:
                            out.steps.append(Step(tool, args, "blocked: samples disagree"))
                            opts = sorted({f"{s.get('tool')}({json.dumps(s.get('args'))})" for s in samples})
                            return self._ask(out, "I'm not sure exactly what you want me to do. I "
                                             "considered: " + "; ".join(opts) + ". Which one do you mean")
                        args = t.normalise(chosen.get("args") or {})

                decision, result = self.broker.execute(tool, args)
                if (decision.reason == f"rejected: {NOT_ARMED}" and not arming_tried
                        and self.registry.get("arm") is not None):
                    # Moving needs an armed base. Asking for that is not left to the model: AIRA-R
                    # asks the operator's confirmer (their signed approval is still the gate), once
                    # per command, then tries the move again (which still needs your yes).
                    arming_tried = True
                    out.guard_events.append(f"{tool} refused while disarmed: asking the operator to arm")
                    arm_step = self._execute("arm", {"armed": True}, out, origin="code: arming to move")
                    evidence.add(arm_step.result.get("data") if arm_step.result.get("ok")
                                 else {"error": arm_step.result.get("error")})
                    if arm_step.mutating:
                        evidence.add(arm_step.readback)
                    if arm_step.verified:
                        decision, result = self.broker.execute(tool, args)
                s = self._step(t, tool, args, decision, result, out)
                evidence.add(result.data if result.ok else {"error": result.error})
                if s.mutating:
                    evidence.add(s.readback)
                # layer 4: a call that fails twice means stop, never keep guessing arguments
                if guard.on(4) and not result.ok and sum(
                        1 for c in out.tool_calls if c.tool == tool and not (c.result or {}).get("ok")) >= 2:
                    out.guard_events.append(f"L4 {tool} failed twice: stopping")
                    out.outcome = "reply"
                    out.text = "\n".join([f"{guard.NOT_SURE} {tool} failed twice, so I stopped."]
                                         + guard.status_lines(out.tool_calls))
                    return out
                messages.append({"role": "assistant", "content": json.dumps({"tool": tool, "args": args})})
                messages.append({"role": "user", "content": _result_message(tool, decision.reason, result, s)})
        except LLMError as exc:
            out.outcome = "error"
            out.text = "\n".join([f"{guard.COULDNT_VERIFY}: I couldn't reach the model ({exc})."]
                                 + guard.status_lines(out.tool_calls))
            return out
        out.outcome = "step_limit"
        out.text = "\n".join([f"{guard.NOT_SURE} I stopped after {self.max_steps} steps without finishing."]
                             + guard.status_lines(out.tool_calls))
        return out

    def _step(self, t, tool: str, args: dict, decision, result: ToolResult, out: AgentRun) -> Step:
        """Record a call's outcome and, for a state change, read the new state back (layer 6)."""
        s = Step(tool, args, decision.reason, result.to_dict())
        if t is not None and result.ok and t.changes_state:
            s.mutating = True
            if t.readback is None:
                s.verified, s.readback = False, "its effect cannot be checked automatically"
            else:
                try:
                    s.verified, s.readback = t.readback(args, result.data)
                except Exception as exc:
                    s.verified, s.readback = False, f"read-back failed: {exc}"
            out.guard_events.append(f"L6 {tool} verified={s.verified}: {s.readback}")
        out.steps.append(s)
        return s

    def _execute(self, tool: str, args: dict, out: AgentRun, origin: str) -> Step:
        decision, result = self.broker.execute(tool, args, origin=origin)
        return self._step(self.registry.get(tool), tool, args, decision, result, out)

    def _ask(self, out: AgentRun, question: str) -> AgentRun:
        q = question.strip() or "Can you tell me more about what you want"
        if not q.endswith("?"):
            q = q.rstrip(".") + "?"
        out.outcome, out.text = "ask", "\n".join(guard.status_lines(out.tool_calls) + [q])
        return out

    def _finish(self, out: AgentRun, messages: list[dict], text: str, ev: guard.Evidence) -> AgentRun:
        calls = out.tool_calls
        ok_calls = [s for s in calls if (s.result or {}).get("ok")]
        lines = guard.status_lines(calls)
        out.outcome = "reply"
        # layer 3: no successful tool result -> no facts
        if not ok_calls and guard.on(3):
            if not calls:
                out.guard_events.append("L3 reply without any tool result replaced")
                out.text = f"{guard.NOT_SURE} I don't have a tool result that answers this."
            else:
                out.guard_events.append("L3/L4 reply after only failed calls replaced by status")
                out.text = "\n".join(lines)
            return out
        # layer 7: reply checker, one regeneration, then a code-built fallback
        problems = guard.check_reply(text, ev) if guard.on(7) else []
        code_written = False
        if problems:
            out.guard_events.append(f"L7 problems: {problems}")
            fb = messages + [
                {"role": "assistant", "content": json.dumps({"tool": "reply", "args": {"text": text}})},
                {"role": "user", "content": "Your reply contains things that are not in the tool results: "
                 + "; ".join(problems) + ". Reply again using only values exactly as they appear in the "
                 "tool results, with the same units."}]
            try:
                text = self.propose(fb, schema=REPLY_ONLY).get("args", {}).get("text", "")
            except LLMError:
                text = ""
            problems = guard.check_reply(text, ev)
            if problems:
                out.guard_events.append(f"L7 still wrong after regeneration: {problems}; using tool output")
                last = ok_calls[-1] if ok_calls else None
                code_written = True
                text = (f"{guard.NOT_SURE[:-1]} how to put that exactly. Here is what {last.tool} returned: "
                        f"{guard.compact(last.result.get('data'))}") if last else guard.NOT_SURE
        # layer 6: no "done" unless a state change was read back
        mutations = [s for s in calls if s.mutating]
        if (guard.on(6) and not code_written and guard.claims_done(text)
                and not any(s.verified for s in mutations)):
            out.guard_events.append("L6 'done' claim without verified read-back removed")
            text = guard.NOT_SURE + " I can't confirm that anything changed."
        # layer 9: "the information is not there" is always said as "I'm not sure"
        if guard.on(9):
            normalised = guard.normalise_abstention(text)
            if normalised != text:
                out.guard_events.append("L9 unavailability reply normalised to 'I'm not sure'")
                text = normalised
        out.text = "\n".join([text] + lines) if text else "\n".join(lines)
        return out


def parse_free_step(content: str) -> dict:
    """Evaluation only (layer 1 off): the first JSON object with a "tool" is the step; text
    without one is taken as a reply."""
    start = content.find("{")
    while start != -1:
        depth = 0
        for i in range(start, len(content)):
            if content[i] == "{":
                depth += 1
            elif content[i] == "}":
                depth -= 1
                if depth == 0:
                    try:
                        data = json.loads(content[start:i + 1])
                    except json.JSONDecodeError:
                        break
                    if isinstance(data, dict) and isinstance(data.get("tool"), str):
                        args = data.get("args")
                        return {"tool": data["tool"], "args": args if isinstance(args, dict) else {}}
                    break
        start = content.find("{", start + 1)
    return {"tool": "reply", "args": {"text": content.strip()}}


def _result_message(tool: str, decision: str, result: ToolResult, step: Step) -> str:
    body = json.dumps(result.to_dict(), default=str)
    if len(body) > 4000:
        body = body[:4000] + "...(truncated)"
    rb = f"\nREAD-BACK: {'verified' if step.verified else 'NOT verified'}: {step.readback}" if step.mutating else ""
    return f"TOOL RESULT for {tool} ({decision}):\n{body}{rb}"
