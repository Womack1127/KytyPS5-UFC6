#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""Tests of framewhat.py, and that the other tools for these logs do not mind its lines. python3 test_framewhat.py"""
import subprocess
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import forkwhat
import framewhat as f
import gtdecide
import gtwhere

REAL = (HERE / "testdata" / "gt-frame.txt").read_text(encoding="utf-8")  # frame_census_tests sample


def make(draws, crowd=0, steps=10):
    """A frame with round numbers: half of it shadows (one atlas with two maps), the rest the picture."""
    half = draws // 2
    return (f"gt-frame: draws={draws}/{draws} steps={steps}/{steps} passes=3 indices={draws * 30} instanced={crowd}/{crowd * 20} indirect=0 vertex=9 index=8 pipes=7 targets=6 rings=2 lost=0 | "
            f"shadow=2/2/{half}/{half * 30} depth=0/0/0/0 scene=1/1/{draws - half}/{(draws - half) * 30} screen=0/0/0/0 flat=0/0/0/0 ui=0/0/0/0 none=0/0/0/0 | crowd={crowd}/{crowd * 20} crowd-shadow=0\n"
            f"gt-frame-passes: shadow 8192x8192:2048x2048=2/2/{half}/{half * 30} | scene 1920x1080x5=1/1/{draws - half}/{(draws - half) * 30}\n"
            f"gt-frame-shaders: kinds=9 | shadow-00000000000000aa={half}/{half} scene-00000000000000bb-00000000000000cc=100/100 rest=7/{draws - half - 100}\n"
            f"gt-frame-steps: kinds=3 groups=50 | 0df40019f205c72d=6/0/50 00000000000000dd=3/3/0 rest=1/{steps - 9}\n")


class Lines(unittest.TestCase):
    def test_the_engines_own_text(self):
        pc = f.read("x\n" + REAL + "y\n")
        self.assertEqual((len(pc["frames"]), pc["broken"]), (1, 0))
        one = pc["frames"][0]
        self.assertEqual(one["head"]["shadow"], (3, 4, 9, 14100))
        self.assertEqual(one["sizes"]["shadow", "8192x8192:2048x2048"], (2, 3, 8, 13800))
        self.assertEqual(one["shaders"][0], ("shadow-a100000000000001", (6, 6)))
        self.assertEqual((one["step-kinds"], one["groups"], one["steps"][1]), (2, 158, ("c200000000000002", (2, 1, 7))))

    def test_nothing_in_the_frame(self):
        empty = REAL.split("\n")[0]
        for old in ("draws=26/26", "steps=5/5"):
            empty = empty.replace(old, old.split("=")[0] + "=0/0")
        for kind in f.KINDS:
            at = empty.index(" " + kind + "=")
            empty = empty[:at] + f" {kind}=0/0/0/0" + empty[empty.index(" ", at + 1):]
        pc = f.read(empty + "\n")
        self.assertEqual((len(pc["frames"]), pc["broken"]), (1, 0))
        self.assertIn("0 draws in", "\n".join(f.report("x", pc, 0, 20)))

    def test_not_whole(self):
        lines = REAL.splitlines()
        bad = ["\n".join(lines[:1] + lines[2:]), "\n".join(lines[:3]), "\n".join(lines[1:]), REAL.replace("steps=5/5", "steps=5/6"), REAL.replace("draws=26/26", "draws=26/27"), REAL.replace("lost=0", "lost=1"),
               REAL.replace("rings=1", "rings=x"), REAL.replace("rings=1 ", ""), REAL.replace("| crowd", "x | crowd"), REAL.replace("screen 1280x720x1=2/2/2/6", "screen 1280x720x1=2/2/3/6"),
               REAL.replace("kinds=10 |", "kinds=10 | C:/x"), REAL.replace("groups=158", "groups=1k"), REAL.replace("c200000000000002=2/1/7", "c200000000000002=1/1/7"), REAL.replace("=1/1 none-", "=1/1 other-"),
               REAL.replace("\ngt-frame-shaders", "\nanother line\ngt-frame-shaders")]
        for text in bad:
            pc = f.read(text)
            self.assertEqual(len(pc["frames"]), 0, text)
            self.assertGreater(pc["broken"], 0, text)

    def test_a_number_that_the_report_took_out(self):
        pc = f.read(REAL.replace("scene-a200000000000002-", "scene-<id>-"))
        self.assertEqual((len(pc["frames"]), pc["broken"]), (1, 0))

    def test_as_players_paste(self):
        pc = f.read("\n".join("> `" + line + "`" for line in REAL.splitlines()))
        self.assertEqual((len(pc["frames"]), pc["broken"]), (1, 0))
        pc = f.read(REAL.replace("\n", "\r\n") + REAL)
        self.assertEqual((len(pc["frames"]), pc["broken"]), (2, 0))


class Table(unittest.TestCase):
    def text(self, *frames, **more):
        return "\n".join(f.report("pc", f.read("".join(frames)), more.get("fight", 1000), more.get("top", 20)))

    def test_mean_of_the_fights(self):
        text = self.text(make(1000), make(2000, crowd=300), make(300))
        self.assertIn("pc: 2 frame(s) of a fight, 1 with fewer than 1000 draws", text)
        self.assertIn("1500 draws (1000 to 2000) in 3 passes, 10 compute steps", text)
        self.assertRegex(text, r"\n  shadow +750  50\.0% +2 +2 +50\.0%\n")
        self.assertRegex(text, r"\n  8192x8192:2048x2048 +750  50\.0% +2 +2\n")
        self.assertRegex(text, r"\n  scene-00000000000000bb-00000000000000cc +100 +6\.7% +100\n  not named +650  43\.3%\n")
        self.assertRegex(text, r"\n  0df40019f205c72d +6  60\.0% +50 +0  \(shadow filter\)\n  00000000000000dd +3  30\.0% +\? +3\n  not named +1  10\.0%\n")
        self.assertIn("crowd, by its known shaders: 150 draws (10.0%), 3000 people", text)

    def test_top(self):
        self.assertRegex(self.text(make(1000), top=1), r"\n  shadow-00000000000000aa +500  50\.0% +500\n  not named +500  50\.0%\n")

    def test_nothing(self):
        self.assertIn("They come with test version 8.", self.text("gt-where: first=1\n"))
        self.assertIn("nothing to work with", self.text(make(300)))
        self.assertIn("crowd: no draw has one", self.text(make(1000)))

    def test_program(self):
        got = subprocess.run([sys.executable, "-I", str(HERE / "framewhat.py"), "-", "--fight", "1", "--top", "3"], input=REAL, capture_output=True, text=True)
        self.assertEqual(got.returncode, 0, got.stderr)
        self.assertIn("26 draws in 12 passes", got.stdout)
        self.assertEqual(subprocess.run([sys.executable, "-I", str(HERE / "framewhat.py")], capture_output=True).returncode, 2)


class Neighbours(unittest.TestCase):
    """The other tools read the same logs: the new lines change nothing for them."""

    def test_the_same_with_the_new_lines(self):
        import test_forkwhat
        import test_gtdecide
        fork, block = test_forkwhat.TWO, test_gtdecide.BLOCK.rstrip("\n") + "\n"
        self.assertEqual(forkwhat.read(fork + REAL + fork), forkwhat.read(fork + fork))
        self.assertEqual(gtdecide.read(block + REAL + block), gtdecide.read(block + block))
        self.assertEqual(gtwhere.read(block + REAL + block), gtwhere.read(block + block))


if __name__ == "__main__":
    unittest.main()
