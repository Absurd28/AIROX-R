# SPDX-License-Identifier: Apache-2.0
"""Unit tests for scripts/msggen/msggen.py. Run: python -m unittest discover -s tests/msggen"""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts" / "msggen"))
import msggen  # noqa: E402


class MsgDir:
    """Writes .msg files into a temporary <root>/<pkg>/msg/ tree."""

    def __init__(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)

    def add(self, pkg: str, name: str, text: str) -> Path:
        path = self.root / pkg / "msg" / f"{name}.msg"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        return path

    def close(self) -> None:
        self._tmp.cleanup()


class ParseTests(unittest.TestCase):
    def setUp(self) -> None:
        self.d = MsgDir()

    def tearDown(self) -> None:
        self.d.close()

    def parse(self, text: str, name: str = "Thing"):
        return msggen.parse_msg(self.d.add("pkg", name, text))

    def bad(self, text: str, fragment: str) -> None:
        with self.assertRaises(msggen.MsgError) as cm:
            self.parse(text)
        self.assertIn(fragment, str(cm.exception))

    def test_types(self) -> None:
        m = self.parse(
            "int32 a\nstring<=8 b\nuint8[4] c\nfloat64[] d\nint16[<=3] e\n"
            "Other f\nother_pkg/Thing g\nstring<=5[<=2] h\n")
        t = {f.name: f.type for f in m.fields}
        self.assertEqual((t["a"].base, t["a"].array), ("int32", ""))
        self.assertEqual(t["b"].string_bound, 8)
        self.assertEqual((t["c"].array, t["c"].array_size), ("fixed", 4))
        self.assertEqual((t["d"].array, t["d"].array_size), ("seq", 0))
        self.assertEqual((t["e"].array, t["e"].array_size), ("seq", 3))
        self.assertEqual(t["f"].base, "pkg/Other")
        self.assertEqual(t["g"].base, "other_pkg/Thing")
        self.assertEqual((t["h"].string_bound, t["h"].array, t["h"].array_size), (5, "seq", 2))

    def test_comments_and_constants(self) -> None:
        m = self.parse(
            "# header comment\n\nuint8 A=3  # trailing\nstring S=\"x # y\"\n"
            "int64 MIN=-9223372036854775808\nfloat32 F=2\nint32 v  # field comment\n")
        consts = {c.name: c.value for c in m.constants}
        self.assertEqual(consts["A"], "3")
        self.assertEqual(consts["S"], '"x # y"')
        self.assertEqual(consts["MIN"], "(-9223372036854775807LL - 1)")
        self.assertEqual(consts["F"], "2.0F")
        self.assertEqual([f.name for f in m.fields], ["v"])

    def test_rejections(self) -> None:
        self.bad("wstring w\n", "not supported")
        self.bad("int32 x 5\n", "default values")
        self.bad("int32 BadName\n", "bad field name")
        self.bad("int32 class\n", "C++ keyword")
        self.bad("int32 a\nint32 a\n", "duplicate")
        self.bad("uint8 C=256\nint32 a\n", "does not fit")
        self.bad("int32<=3 a\n", "only string")
        self.bad("int32[0] a\n", "positive")
        self.bad("Header h\n", "std_msgs")
        self.bad("# nothing\n", "without fields")

    def test_snake_case(self) -> None:
        self.assertEqual(msggen.snake_case("ActionRecord"), "action_record")
        self.assertEqual(msggen.snake_case("AllTypes"), "all_types")
        self.assertEqual(msggen.snake_case("IMUData"), "imu_data")
        self.assertEqual(msggen.snake_case("Time"), "time")


class MainTests(unittest.TestCase):
    def setUp(self) -> None:
        self.d = MsgDir()
        self.out = self.d.root / "out"

    def tearDown(self) -> None:
        self.d.close()

    def test_generates_header(self) -> None:
        a = self.d.add("pkg", "Inner", "uint8 x\n")
        b = self.d.add("pkg", "OuterThing", "Inner[2] pair\nstring name\n")
        self.assertEqual(msggen.main(["--out-dir", str(self.out), str(a), str(b)]), 0)
        text = (self.out / "pkg" / "msg" / "outer_thing.hpp").read_text(encoding="utf-8")
        self.assertIn("namespace pkg::msg {", text)
        self.assertIn('#include "pkg/msg/inner.hpp"', text)
        self.assertIn("std::array<::pkg::msg::Inner, 2> pair{};", text)
        self.assertIn("inline void encode(::airoxr::CdrWriter& w, const OuterThing& m)", text)

    def test_list_outputs_writes_nothing(self) -> None:
        a = self.d.add("pkg", "Inner", "uint8 x\n")
        self.assertEqual(msggen.main(["--out-dir", str(self.out), "--list-outputs", str(a)]), 0)
        self.assertFalse(self.out.exists())

    def test_missing_dependency_fails(self) -> None:
        b = self.d.add("pkg", "Outer", "Missing m\n")
        self.assertEqual(msggen.main(["--out-dir", str(self.out), str(b)]), 1)

    def test_cycle_fails(self) -> None:
        a = self.d.add("pkg", "A", "B b\n")
        b = self.d.add("pkg", "B", "A a\n")
        self.assertEqual(msggen.main(["--out-dir", str(self.out), str(a), str(b)]), 1)

    def test_wstring_fails(self) -> None:
        a = self.d.add("pkg", "W", "wstring w\n")
        self.assertEqual(msggen.main(["--out-dir", str(self.out), str(a)]), 1)


if __name__ == "__main__":
    unittest.main()
