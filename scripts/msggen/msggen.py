#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate C++17 message types with CDR encode/decode from ROS 2 .msg files.

Each input path must look like <root>/<package>/msg/<Name>.msg. For each one
this writes <out-dir>/<package>/msg/<snake_name>.hpp holding:

  - struct <package>::msg::<Name> with the fields and constants,
  - operator== and operator!=,
  - encode(airoxr::CdrWriter&, const Name&) and decode(airoxr::CdrReader&, Name&),
    which airoxr::serialize() and airoxr::deserialize() call.

Supported: bool, byte, char, int8..uint64, float32, float64, string,
string<=N, fixed arrays T[N], sequences T[] and T[<=N], nested message types
(Name or package/Name), and constants. Anything else (wstring, default
values, ...) is an error, so unsupported input never produces wrong code.

Usage:
  msggen.py --out-dir DIR [--capacities FILE] FILE.msg...   generate headers
  msggen.py --out-dir DIR --list-outputs FILE.msg...        print the paths only

--capacities names a file of "<package>/<Name>.<field> <N>" lines (# starts a
comment). Each sets the capacity of one unbounded field (a string, or a
sequence) when messages use fixed containers; otherwise fields of that kind
get CONFIG_AIROXR_MSG_DEFAULT_CAPACITY. Only the storage changes: the wire
format, the bounds checked on decode and the type hashes stay those of the
.msg file, so ROS 2 sees the same type.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

PRIMITIVES = {
    # name: (C++ type, size in bytes)
    "bool": ("bool", 1),
    "byte": ("std::uint8_t", 1),
    "char": ("std::uint8_t", 1),
    "int8": ("std::int8_t", 1),
    "uint8": ("std::uint8_t", 1),
    "int16": ("std::int16_t", 2),
    "uint16": ("std::uint16_t", 2),
    "int32": ("std::int32_t", 4),
    "uint32": ("std::uint32_t", 4),
    "int64": ("std::int64_t", 8),
    "uint64": ("std::uint64_t", 8),
    "float32": ("float", 4),
    "float64": ("double", 8),
}
INTEGER_RANGES = {
    "byte": (0, 2**8 - 1), "char": (0, 2**8 - 1),
    "int8": (-(2**7), 2**7 - 1), "uint8": (0, 2**8 - 1),
    "int16": (-(2**15), 2**15 - 1), "uint16": (0, 2**16 - 1),
    "int32": (-(2**31), 2**31 - 1), "uint32": (0, 2**32 - 1),
    "int64": (-(2**63), 2**63 - 1), "uint64": (0, 2**64 - 1),
}
CPP_KEYWORDS = {
    "alignas", "alignof", "and", "asm", "auto", "bool", "break", "case", "catch", "char",
    "class", "const", "constexpr", "continue", "default", "delete", "do", "double", "else",
    "enum", "explicit", "export", "extern", "false", "float", "for", "friend", "goto", "if",
    "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "not", "nullptr",
    "operator", "or", "private", "protected", "public", "register", "return", "short",
    "signed", "sizeof", "static", "struct", "switch", "template", "this", "throw", "true",
    "try", "typedef", "typename", "union", "unsigned", "using", "virtual", "void",
    "volatile", "while", "xor",
}

TYPE_RE = re.compile(
    r"^(?P<base>[A-Za-z][A-Za-z0-9_]*(?:/[A-Za-z][A-Za-z0-9_]*)?)"
    r"(?:<=(?P<sbound>[0-9]+))?"
    r"(?:\[(?P<bounded><=)?(?P<n>[0-9]*)\])?$"
)
FIELD_NAME_RE = re.compile(r"^[a-z][a-z0-9_]*$")
CONST_NAME_RE = re.compile(r"^[A-Z][A-Z0-9_]*$")
MSG_NAME_RE = re.compile(r"^[A-Z][A-Za-z0-9]*$")
PKG_NAME_RE = re.compile(r"^[a-z][a-z0-9_]*$")


class MsgError(Exception):
    """A .msg file uses something msggen does not support, or is malformed."""


@dataclass
class Type:
    base: str                  # primitive name, "string", or "pkg/Name"
    string_bound: int = 0      # string<=N (0: unbounded)
    array: str = ""            # "", "fixed", "seq"
    array_size: int = 0        # N for fixed arrays, bound for sequences (0: unbounded)
    capacity: int = 0          # storage for an unbounded string or sequence (0: default)

    @property
    def is_primitive(self) -> bool:
        return self.base in PRIMITIVES

    @property
    def is_string(self) -> bool:
        return self.base == "string"

    @property
    def is_nested(self) -> bool:
        return not self.is_primitive and not self.is_string


@dataclass
class Field:
    type: Type
    name: str


@dataclass
class Constant:
    type: str
    name: str
    value: str


@dataclass
class Message:
    package: str
    name: str
    path: Path
    fields: list[Field] = field(default_factory=list)
    constants: list[Constant] = field(default_factory=list)

    @property
    def full_name(self) -> str:
        return f"{self.package}/{self.name}"


def snake_case(name: str) -> str:
    """ActionRecord -> action_record, the same rule ROS 2 uses for header names."""
    s = re.sub(r"(.)([A-Z][a-z]+)", r"\1_\2", name)
    s = re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", s)
    return s.lower()


def parse_type(text: str, package: str, where: str) -> Type:
    m = TYPE_RE.match(text)
    if not m:
        raise MsgError(f"{where}: cannot parse type '{text}'")
    base = m.group("base")
    if base in ("wstring",):
        raise MsgError(f"{where}: '{base}' is not supported")
    if base == "Header":
        # ROS shorthand: a bare Header is std_msgs/Header in any package.
        base = "std_msgs/Header"
    if m.group("sbound") is not None and base != "string":
        raise MsgError(f"{where}: only string can have a <=N bound")
    t = Type(base=base)
    if base == "string" and m.group("sbound") is not None:
        t.string_bound = int(m.group("sbound"))
        if t.string_bound == 0:
            raise MsgError(f"{where}: string<=0 is not allowed")
    if base not in PRIMITIVES and base != "string":
        t.base = base if "/" in base else f"{package}/{base}"
        pkg, name = t.base.split("/")
        if not PKG_NAME_RE.match(pkg) or not MSG_NAME_RE.match(name):
            raise MsgError(f"{where}: '{text}' is not a valid message type name")
    if text.endswith("]"):
        n = m.group("n")
        if m.group("bounded"):
            if not n or int(n) == 0:
                raise MsgError(f"{where}: sequence bound must be a positive number")
            t.array, t.array_size = "seq", int(n)
        elif n:
            if int(n) == 0:
                raise MsgError(f"{where}: fixed array size must be positive")
            t.array, t.array_size = "fixed", int(n)
        else:
            t.array, t.array_size = "seq", 0
    return t


def parse_constant_value(type_name: str, raw: str, where: str) -> str:
    """Return the C++ literal for a constant, after checking it fits its type."""
    raw = raw.strip()
    if type_name == "string":
        if len(raw) >= 2 and raw[0] == raw[-1] and raw[0] in "\"'":
            raw = raw[1:-1]
        escaped = raw.replace("\\", "\\\\").replace('"', '\\"')
        return f'"{escaped}"'
    raw = raw.split("#", 1)[0].strip()
    if type_name == "bool":
        if raw.lower() in ("true", "1"):
            return "true"
        if raw.lower() in ("false", "0"):
            return "false"
        raise MsgError(f"{where}: bad bool constant '{raw}'")
    if type_name in INTEGER_RANGES:
        try:
            v = int(raw, 0)
        except ValueError:
            raise MsgError(f"{where}: bad integer constant '{raw}'") from None
        lo, hi = INTEGER_RANGES[type_name]
        if not lo <= v <= hi:
            raise MsgError(f"{where}: constant {v} does not fit {type_name}")
        if type_name == "int64" and v == lo:
            return "(-9223372036854775807LL - 1)"
        suffix = {"int64": "LL", "uint64": "ULL", "uint32": "U"}.get(type_name, "")
        return f"{v}{suffix}"
    if type_name in ("float32", "float64"):
        try:
            float(raw)
        except ValueError:
            raise MsgError(f"{where}: bad float constant '{raw}'") from None
        lit = raw if any(c in raw for c in ".eE") else raw + ".0"
        return lit + ("F" if type_name == "float32" else "")
    raise MsgError(f"{where}: constants of type '{type_name}' are not supported")


def parse_msg(path: Path) -> Message:
    path = Path(path)
    if path.suffix != ".msg" or path.parent.name != "msg":
        raise MsgError(f"{path}: expected <package>/msg/<Name>.msg")
    package, name = path.parent.parent.name, path.stem
    if not PKG_NAME_RE.match(package):
        raise MsgError(f"{path}: bad package name '{package}'")
    if not MSG_NAME_RE.match(name):
        raise MsgError(f"{path}: bad message name '{name}'")
    msg = Message(package=package, name=name, path=path)
    seen: set[str] = set()
    for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        where = f"{path}:{lineno}"
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        parts = stripped.split(None, 1)
        if len(parts) < 2:
            raise MsgError(f"{where}: expected '<type> <name>'")
        type_text, rest = parts
        # Constant: TYPE NAME=VALUE (a string constant's value may contain '#').
        const = re.match(r"^([A-Za-z][A-Za-z0-9_]*)\s*=\s*(.*)$", rest)
        if const:
            cname, raw = const.group(1), const.group(2)
            if not CONST_NAME_RE.match(cname):
                raise MsgError(f"{where}: constant names must be UPPER_CASE")
            if type_text not in PRIMITIVES and type_text != "string":
                raise MsgError(f"{where}: constants must have a primitive or string type")
            if cname in seen:
                raise MsgError(f"{where}: duplicate name '{cname}'")
            seen.add(cname)
            msg.constants.append(Constant(type_text, cname, parse_constant_value(type_text, raw, where)))
            continue
        rest = rest.split("#", 1)[0].strip()
        tokens = rest.split()
        if len(tokens) != 1:
            raise MsgError(f"{where}: default values are not supported ('{rest}')")
        fname = tokens[0]
        if not FIELD_NAME_RE.match(fname) or "__" in fname or fname.endswith("_"):
            raise MsgError(f"{where}: bad field name '{fname}'")
        if fname in CPP_KEYWORDS:
            raise MsgError(f"{where}: field name '{fname}' is a C++ keyword")
        if fname in seen:
            raise MsgError(f"{where}: duplicate name '{fname}'")
        seen.add(fname)
        msg.fields.append(Field(parse_type(type_text, package, where), fname))
    if not msg.fields:
        raise MsgError(f"{path}: messages without fields are not supported")
    return msg


# ---------------------------------------------------------------------------
# C++ generation
# ---------------------------------------------------------------------------

def cpp_name(full: str) -> str:
    pkg, name = full.split("/")
    return f"::{pkg}::msg::{name}"


def element_cpp(t: Type, capacity: int = 0) -> str:
    if t.is_primitive:
        return PRIMITIVES[t.base][0]
    if t.is_string:
        if capacity:
            return f"::airoxr::msg_string<{t.string_bound}, {capacity}>"
        return f"::airoxr::msg_string<{t.string_bound}>"
    return cpp_name(t.base)


def field_cpp(t: Type) -> str:
    if t.array == "fixed":
        return f"std::array<{element_cpp(t)}, {t.array_size}>"
    if t.array == "seq":
        if t.capacity:
            return f"::airoxr::msg_vector<{element_cpp(t)}, {t.array_size}, {t.capacity}>"
        return f"::airoxr::msg_vector<{element_cpp(t)}, {t.array_size}>"
    return element_cpp(t, t.capacity)


def apply_capacities(msgs: list[Message], path: Path) -> None:
    """Set Type.capacity from a capacities file (see the module docstring).

    Lines for messages not in msgs are ignored (callers generate subsets); a
    line naming a missing field, or a field that is not unbounded, is an error.
    """
    by_name = {m.full_name: m for m in msgs}
    for number, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        where = f"{path}:{number}"
        parts = line.split()
        if len(parts) != 2 or "." not in parts[0] or not parts[1].isdigit() or int(parts[1]) == 0:
            raise MsgError(f"{where}: expected '<package>/<Name>.<field> <N>' with N > 0")
        msg_name, field_name = parts[0].rsplit(".", 1)
        if msg_name not in by_name:
            continue
        match = [f for f in by_name[msg_name].fields if f.name == field_name]
        if not match:
            raise MsgError(f"{where}: {msg_name} has no field {field_name}")
        t = match[0].type
        unbounded = (t.array == "seq" and t.array_size == 0) or (
            t.array == "" and t.is_string and t.string_bound == 0)
        if not unbounded:
            raise MsgError(f"{where}: {msg_name}.{field_name} is not an unbounded string or sequence")
        t.capacity = int(parts[1])


def encode_element(t: Type, expr: str) -> str:
    if t.is_primitive:
        return f"w.write({expr});"
    if t.is_string:
        return f"w.write_string({expr}, {t.string_bound});"
    return f"encode(w, {expr});"


def decode_element(t: Type, expr: str) -> str:
    if t.is_primitive:
        # Through a local, so sequences of bool (std::vector<bool>) work too.
        return f"{{ {PRIMITIVES[t.base][0]} v{{}}; r.read(v); {expr} = v; }}"
    if t.is_string:
        return f"r.read_string({expr}, {t.string_bound});"
    return f"decode(r, {expr});"


# Field type ids of type_description_interfaces/msg/FieldType (ROS 2, REP 2011).
TYPE_IDS = {
    "int8": 2, "uint8": 3, "int16": 4, "uint16": 5, "int32": 6, "uint32": 7,
    "int64": 8, "uint64": 9, "float32": 10, "float64": 11, "char": 13,
    "bool": 15, "byte": 16, "string": 17,
}
TYPE_ID_NESTED = 1
TYPE_ID_BOUNDED_STRING = 21
TYPE_ID_STEP = {"": 0, "fixed": 48, "bounded": 96, "unbounded": 144}


def ros_type_name(base: str) -> str:
    """pkg/Name -> pkg/msg/Name, the name ROS 2 type descriptions use."""
    pkg, name = base.split("/")
    return f"{pkg}/msg/{name}"


def dds_type_name(msg: Message) -> str:
    """The type name rmw_zenoh puts in keys: pkg::msg::dds_::Name_."""
    return f"{msg.package}::msg::dds_::{msg.name}_"


def _field_description(f: Field) -> dict:
    t = f.type
    if t.array == "fixed":
        step, capacity = TYPE_ID_STEP["fixed"], t.array_size
    elif t.array == "seq" and t.array_size:
        step, capacity = TYPE_ID_STEP["bounded"], t.array_size
    elif t.array == "seq":
        step, capacity = TYPE_ID_STEP["unbounded"], 0
    else:
        step, capacity = 0, 0
    nested = ""
    string_capacity = 0
    if t.is_nested:
        tid = TYPE_ID_NESTED
        nested = ros_type_name(t.base)
    elif t.is_string and t.string_bound:
        tid = TYPE_ID_BOUNDED_STRING
        string_capacity = t.string_bound
    else:
        tid = TYPE_IDS[t.base]
    return {
        "name": f.name,
        "type": {
            "type_id": step + tid,
            "capacity": capacity,
            "string_capacity": string_capacity,
            "nested_type_name": nested,
        },
    }


def type_hash(msg: Message, by_name: dict[str, Message]) -> str:
    """RIHS01 type hash (REP 2011): SHA-256 of the JSON type description,
    default values left out, as rosidl_generator_type_description computes it.
    tests/check_type_hashes.py compares it with rosbags and a published value."""
    described: dict[str, dict] = {}

    def describe(m: Message) -> None:
        name = ros_type_name(m.full_name)
        if name in described:
            return
        fields = [_field_description(f) for f in m.fields] or [{
            "name": "structure_needs_at_least_one_member",
            "type": {"type_id": TYPE_IDS["uint8"], "capacity": 0, "string_capacity": 0,
                     "nested_type_name": ""},
        }]
        described[name] = {"type_name": name, "fields": fields}
        for f in m.fields:
            if f.type.is_nested:
                describe(by_name[f.type.base])

    describe(msg)
    own = ros_type_name(msg.full_name)
    doc = {
        "type_description": described[own],
        "referenced_type_descriptions": [d for n, d in sorted(described.items()) if n != own],
    }
    return "RIHS01_" + hashlib.sha256(json.dumps(doc).encode()).hexdigest()


def generate(msg: Message, by_name: dict[str, Message] | None = None) -> str:
    deps = sorted({f.type.base for f in msg.fields if f.type.is_nested})
    has_string = any(f.type.is_string for f in msg.fields)
    has_seq = any(f.type.array == "seq" for f in msg.fields)
    has_fixed = any(f.type.array == "fixed" for f in msg.fields)
    guard = f"AIROXR_GEN_{msg.package.upper()}_MSG_{snake_case(msg.name).upper()}_HPP"

    out: list[str] = []
    emit = out.append
    emit("// SPDX-License-Identifier: Apache-2.0")
    emit(f"// Generated by scripts/msggen/msggen.py from {msg.package}/msg/{msg.name}.msg. Do not edit.")
    emit(f"#ifndef {guard}")
    emit(f"#define {guard}")
    emit("")
    if has_fixed:
        emit("#include <array>")
    emit("#include <cstddef>")
    emit("#include <cstdint>")
    emit("")
    emit('#include "airoxr/cdr.hpp"')
    if has_string or has_seq:
        emit('#include "airoxr/msg_containers.hpp"')
    for dep in deps:
        pkg, name = dep.split("/")
        emit(f'#include "{pkg}/msg/{snake_case(name)}.hpp"')
    emit("")
    emit(f"namespace {msg.package}::msg {{")
    emit("")
    emit(f"struct {msg.name} {{")
    for c in msg.constants:
        if c.type == "string":
            emit(f"    static constexpr const char* {c.name} = {c.value};")
        else:
            emit(f"    static constexpr {PRIMITIVES[c.type][0]} {c.name} = {c.value};")
    if msg.constants:
        emit("")
    if by_name is not None:
        emit("    // ROS 2 type identity, as rmw_zenoh uses it in keys.")
        emit(f'    static constexpr const char* kRosTypeName = "{ros_type_name(msg.full_name)}";')
        emit(f'    static constexpr const char* kDdsTypeName = "{dds_type_name(msg)}";')
        emit(f'    static constexpr const char* kTypeHash = "{type_hash(msg, by_name)}";')
        emit("")
    for f in msg.fields:
        emit(f"    {field_cpp(f.type)} {f.name}{{}};")
    emit("};")
    emit("")

    n = msg.name
    emit(f"inline bool operator==(const {n}& a, const {n}& b) {{")
    cmp = " &&\n           ".join(f"a.{f.name} == b.{f.name}" for f in msg.fields)
    emit(f"    return {cmp};")
    emit("}")
    emit(f"inline bool operator!=(const {n}& a, const {n}& b) {{ return !(a == b); }}")
    emit("")

    emit(f"inline void encode(::airoxr::CdrWriter& w, const {n}& m) noexcept {{")
    for f in msg.fields:
        t, expr = f.type, f"m.{f.name}"
        if t.array == "fixed":
            emit(f"    for (std::size_t i = 0; i < {t.array_size}U; ++i) {{")
            emit(f"        {encode_element(t, expr + '[i]')}")
            emit("    }")
        elif t.array == "seq":
            emit(f"    w.write_count({expr}.size(), {t.array_size});")
            emit(f"    for (std::size_t i = 0; i < {expr}.size() && w.ok(); ++i) {{")
            emit(f"        {encode_element(t, expr + '[i]')}")
            emit("    }")
        else:
            emit(f"    {encode_element(t, expr)}")
    emit("}")
    emit("")

    emit(f"inline void decode(::airoxr::CdrReader& r, {n}& m) noexcept {{")
    for f in msg.fields:
        t, expr = f.type, f"m.{f.name}"
        if t.array == "fixed":
            emit(f"    for (std::size_t i = 0; i < {t.array_size}U && r.ok(); ++i) {{")
            emit(f"        {decode_element(t, expr + '[i]')}")
            emit("    }")
        elif t.array == "seq":
            emit("    {")
            emit("        std::size_t count = 0;")
            emit(f"        r.read_count(count, {t.array_size});")
            emit(f"        if (r.ok() && !::airoxr::msg_resize({expr}, count)) {{")
            emit("            r.fail(::airoxr::CdrError::kBoundExceeded);")
            emit("        }")
            emit(f"        for (std::size_t i = 0; i < count && r.ok(); ++i) {{")
            emit(f"            {decode_element(t, expr + '[i]')}")
            emit("        }")
            emit("    }")
        else:
            emit(f"    {decode_element(t, expr)}")
    emit("}")
    emit("")
    emit(f"}}  // namespace {msg.package}::msg")
    emit("")
    emit(f"#endif  // {guard}")
    return "\n".join(out) + "\n"


def output_path(out_dir: Path, msg: Message) -> Path:
    return out_dir / msg.package / "msg" / f"{snake_case(msg.name)}.hpp"


def check_dependencies(msgs: list[Message]) -> None:
    known = {m.full_name for m in msgs}
    for m in msgs:
        for f in m.fields:
            if f.type.is_nested and f.type.base not in known:
                raise MsgError(f"{m.path}: field '{f.name}' uses unknown type '{f.type.base}'"
                               " (pass its .msg file too)")
    # Reject cycles: a message cannot contain itself by value.
    graph = {m.full_name: {f.type.base for f in m.fields if f.type.is_nested} for m in msgs}
    state: dict[str, int] = {}

    def visit(node: str, trail: list[str]) -> None:
        if state.get(node) == 1:
            raise MsgError("message types contain each other: " + " -> ".join(trail + [node]))
        if state.get(node) == 2:
            return
        state[node] = 1
        for dep in sorted(graph[node]):
            visit(dep, trail + [node])
        state[node] = 2

    for node in sorted(graph):
        visit(node, [])


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out-dir", required=True, type=Path)
    ap.add_argument("--list-outputs", action="store_true", help="print output paths, write nothing")
    ap.add_argument("--capacities", type=Path, help="capacities of unbounded fields (see above)")
    ap.add_argument("msg_files", nargs="+", type=Path)
    args = ap.parse_args(argv)
    try:
        msgs = [parse_msg(p) for p in args.msg_files]
        names = [m.full_name for m in msgs]
        dupes = {n for n in names if names.count(n) > 1}
        if dupes:
            raise MsgError(f"defined more than once: {', '.join(sorted(dupes))}")
        check_dependencies(msgs)
        if args.capacities is not None:
            apply_capacities(msgs, args.capacities)
        by_name = {m.full_name: m for m in msgs}
    except MsgError as e:
        print(f"msggen: error: {e}", file=sys.stderr)
        return 1
    except OSError as e:
        print(f"msggen: error: {e}", file=sys.stderr)
        return 1
    for m in msgs:
        dest = output_path(args.out_dir, m)
        if args.list_outputs:
            print(dest.as_posix())
            continue
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(generate(m, by_name), encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
