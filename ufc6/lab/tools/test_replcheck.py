#!/usr/bin/env python3
"""test_replcheck.py - Tests for replcheck.py on the 3 verified pairs + synthetic broken copies."""

from __future__ import annotations

import re
import tempfile
import unittest
from pathlib import Path

import replcheck

DATA_DIR = Path(__file__).resolve().parent


def _find_sample(rel: str) -> Path:
    candidates = [
        DATA_DIR / rel,
        Path("/working_dir/c_de17bc47f39bdff1/work") / rel,
        Path.cwd() / rel,
    ]
    for c in candidates:
        if c.exists():
            return c
    raise FileNotFoundError(f"Could not find sample {rel}")


PAIR_0E9D = (
    _find_sample("interface/0e9d8b7f_translation_base_068230f5.spvasm"),
    _find_sample("interface/0e9d8b7f_replacement.spvasm"),
)
PAIR_2EF9 = (
    _find_sample("interface/2ef93a49_translation_pro_b4d038fa.spvasm"),
    _find_sample("interface/2ef93a49_replacement.spvasm"),
)
PAIR_BA78 = (
    _find_sample("interface/ba78160c_translation_pro_36383440.spvasm"),
    _find_sample("interface/ba78160c_replacement.spvasm"),
)


class TestReplCheck(unittest.TestCase):
    def test_verified_lighting_0e9d8b7f(self) -> None:
        t = replcheck.parse_spvasm(PAIR_0E9D[0])
        r = replcheck.parse_spvasm(PAIR_0E9D[1])
        msgs, code = replcheck.compare_modules(t, r, (8, 8, 1))
        self.assertIn(code, (0, 1), replcheck.format_check_output(msgs, code))
        self.assertFalse(any(lvl == "ERROR" for lvl, _ in msgs))

    def test_verified_hair_2ef93a49(self) -> None:
        t = replcheck.parse_spvasm(PAIR_2EF9[0])
        r = replcheck.parse_spvasm(PAIR_2EF9[1])
        msgs, code = replcheck.compare_modules(t, r, (16, 16, 1))
        self.assertEqual(code, 1, replcheck.format_check_output(msgs, code))
        self.assertTrue(any(lvl == "WARNING" and "LocalSize differs" in txt for lvl, txt in msgs))
        self.assertFalse(any(lvl == "ERROR" for lvl, _ in msgs))

    def test_verified_bvh_ba78160c(self) -> None:
        t = replcheck.parse_spvasm(PAIR_BA78[0])
        r = replcheck.parse_spvasm(PAIR_BA78[1])
        msgs, code = replcheck.compare_modules(t, r, (64, 1, 1))
        self.assertEqual(code, 1, replcheck.format_check_output(msgs, code))
        self.assertTrue(any(lvl == "WARNING" and "LocalSize differs" in txt for lvl, txt in msgs))
        self.assertFalse(any(lvl == "ERROR" for lvl, _ in msgs))

    def test_broken_binding_moved(self) -> None:
        text = PAIR_0E9D[1].read_text(encoding="utf-8", errors="replace")
        # Move %image_3 from Binding 3 to Binding 99
        broken = text.replace("OpDecorate %image_3 Binding 3", "OpDecorate %image_3 Binding 99", 1)
        self.assertNotEqual(text, broken)
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "broken_binding.spvasm"
            p.write_bytes(broken.replace("\n", "\r\n").encode("utf-8"))  # CRLF test too
            t = replcheck.parse_spvasm(PAIR_0E9D[0])
            r = replcheck.parse_spvasm(p)
            msgs, code = replcheck.compare_modules(t, r)
            self.assertEqual(code, 2, replcheck.format_check_output(msgs, code))
            self.assertTrue(any(lvl == "ERROR" and "binding=3" in txt for lvl, txt in msgs))
            self.assertTrue(any(lvl == "ERROR" and "binding=99" in txt for lvl, txt in msgs))

    def test_broken_image_format_changed(self) -> None:
        text = PAIR_0E9D[1].read_text(encoding="utf-8", errors="replace")
        # Change storage image %image_31 format from Unknown to Rgba32f
        broken = text.replace("OpTypeImage %float 2D 0 0 0 2 Unknown", "OpTypeImage %float 2D 0 0 0 2 Rgba32f", 1)
        self.assertNotEqual(text, broken)
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "broken_format.spvasm"
            p.write_text(broken, encoding="utf-8")
            t = replcheck.parse_spvasm(PAIR_0E9D[0])
            r = replcheck.parse_spvasm(p)
            msgs, code = replcheck.compare_modules(t, r)
            self.assertEqual(code, 2, replcheck.format_check_output(msgs, code))
            self.assertTrue(any(lvl == "ERROR" and "binding=31" in txt and "image" in txt for lvl, txt in msgs))

    def test_broken_push_block_shrunk(self) -> None:
        text = PAIR_0E9D[1].read_text(encoding="utf-8", errors="replace")
        # Shrink push constant array from %uint_32 (128 B) to %uint_4 (16 B)
        broken = text.replace(
            "%_arr_uint_uint_32 = OpTypeArray %uint %uint_32",
            "%_arr_uint_uint_32 = OpTypeArray %uint %uint_4",
            1,
        )
        self.assertNotEqual(text, broken)
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "broken_push.spvasm"
            p.write_text(broken, encoding="utf-8")
            t = replcheck.parse_spvasm(PAIR_0E9D[0])
            r = replcheck.parse_spvasm(p)
            msgs, code = replcheck.compare_modules(t, r)
            self.assertEqual(code, 2, replcheck.format_check_output(msgs, code))
            self.assertTrue(any(lvl == "ERROR" and "push constants" in txt and "shrunk" in txt for lvl, txt in msgs))

    def test_broken_dropped_nonwritable(self) -> None:
        text = PAIR_0E9D[1].read_text(encoding="utf-8", errors="replace")
        broken = re.sub(r"^\s*OpDecorate %buffers NonWritable\s*$", "", text, flags=re.M)
        broken = re.sub(r"^\s*OpMemberDecorate %Buf 0 NonWritable\s*$", "", broken, flags=re.M)
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "broken_nw.spvasm"
            p.write_text(broken, encoding="utf-8")
            t = replcheck.parse_spvasm(PAIR_0E9D[0])
            r = replcheck.parse_spvasm(p)
            msgs, code = replcheck.compare_modules(t, r)
            self.assertEqual(code, 2, replcheck.format_check_output(msgs, code))
            self.assertTrue(any(lvl == "ERROR" and "NonWritable" in txt for lvl, txt in msgs))


if __name__ == "__main__":
    unittest.main()