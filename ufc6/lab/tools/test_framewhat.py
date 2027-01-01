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


def make(draws, crowd=0, steps=10, card=0):
    """A frame with round numbers: half of it shadows (one atlas with two maps), the rest the picture."""
    half = draws // 2
    return (f"gt-frame: draws={draws}/{draws} steps={steps}/{steps} passes=3 indices={draws * 3 // 100}k indirect={card} instanced={crowd}/{crowd * 20} vertex=9 pipes=7 targets=6 | "
            f"shadow=2/2/{half}/{half * 3 // 100}k scene=1/1/{draws - half}/{half * 3 // 100}k | crowd={crowd}/{crowd * 20}/0\n"
            f"gt-frame-passes: shadow 8192x8192:2048x2048=2/2/{half} | scene 1920x1080x5=1/1/{draws - half}\n"
            f"gt-frame-shaders: kinds=9 | shadow-00000aa={half} scene-00000bb-00000cc=100/200 rest=7/{draws - half - 100}\n"
            f"gt-frame-steps: kinds=3 groups=50 | 0df4001=6/0/50 00000dd=3/3/0 rest=1/{steps - 9}\n")


class Lines(unittest.TestCase):
    def test_the_engines_own_text(self):
        pc = f.read("x\n" + REAL + "y\n")
        self.assertEqual((len(pc["frames"]), pc["broken"]), (1, 0))
        one = pc["frames"][0]
        self.assertEqual(one["head"]["shadow"], (3, 4, 9, 14000))
        self.assertEqual(one["sizes"]["shadow", "8192x8192:2048x2048"], (2, 3, 8))
        self.assertEqual(one["shaders"][0], ("shadow-a100000", (6, 6)))
        self.assertEqual(one["shaders"][3], ("shadow-52b4cf2", (2, 40)))
        self.assertEqual((one["step-kinds"], one["groups"], one["steps"][1]), (2, 158, ("c200000", (2, 1, 7))))

    def test_nothing_in_the_frame(self):
        pc = f.read("gt-frame: draws=0/0 steps=0/0 passes=0 indices=0 indirect=0 instanced=0/0 vertex=0 pipes=0 targets=0 | crowd=0/0/0\n")
        self.assertEqual((len(pc["frames"]), pc["broken"]), (1, 0))
        self.assertIn("0 draws in", "\n".join(f.report("x", pc, 0, 20)))

    def test_not_whole(self):
        lines = REAL.splitlines()
        bad = ["\n".join(lines[:1] + lines[2:]), "\n".join(lines[:2] + lines[3:]), "\n".join(lines[1:]), REAL.replace("steps=5/5", "steps=5/6"), REAL.replace("draws=26/26", "draws=26/27"),
               REAL.replace("pipes=6", "pipes=x"), REAL.replace("pipes=6 ", ""), REAL.replace(" none=1/1/1/12", ""), REAL.replace("none=1/1/1/12", "none=1/1/1/12 none=1/1/1/12"), REAL.replace("| crowd", "x | crowd"), REAL.replace("screen 1280x720x1=2/2/2", "screen 1280x720x1=2/2/3"),
               REAL.replace("kinds=10 |", "kinds=10 | C:/x"), REAL.replace("groups=158", "groups=1m"), REAL.replace("c200000=2/1/7", "c200000=1/1/7"), REAL.replace("=1 none-", "=1 other-")]
        for text in bad:
            pc = f.read(text)
            self.assertEqual(len(pc["frames"]), 0, text)
            self.assertGreater(pc["broken"], 0, text)

    def test_the_end_is_cut_off(self):
        lines = REAL.splitlines()
        for have in (1, 2, 3):
            pc = f.read("\n".join(lines[:have]))
            self.assertEqual((len(pc["frames"]), pc["broken"], pc["frames"][0]["cut"], len(pc["frames"][0]["has"])), (1, 0, True, have - 1))
            text = "\n".join(f.report("x", pc, 1, 20))
            self.assertIn("1 of them without the last lines", text)
            self.assertEqual([t in text for t in ("kind of draw", "shadow maps, by size", "shaders: kind-", "compute steps, by")], [True, have > 1, have > 2, False])
        pc = f.read(REAL.replace("\ngt-frame-shaders", "\nanother line\ngt-frame-shaders"))  # What stands behind another line belongs to nobody.
        self.assertEqual((len(pc["frames"]), pc["broken"]), (1, 2))
        self.assertNotIn("without the last lines", "\n".join(f.report("x", f.read(REAL), 1, 20)))

    def test_numbers_that_cannot_be(self):
        for old, new, say in (("crowd=3/60/2", "crowd=36/60/2", "crowd="), ("crowd=3/60/2", "crowd=3/60/4", "crowd="), ("indirect=1 ", "indirect=100 ", "from the card"), ("instanced=5/", "instanced=55/", "with copies"),
                              ("pipes=6 ", "pipes=66 ", "pipelines"), ("flat=1/1/1/6", "flat=2/1/1/6", "more maps"), ("shadow=3/4/9", "shadow=3/14/9", "more maps"), ("1024x1024=1/1/1 ", "1024x1024=1/2/1 ", "more maps"),
                              ("passes=12 ", "passes=2 ", "passes="), ("passes=12 ", "passes=120 ", "passes="), ("2048x2048=2/3/8", "2048x2048=3/3/8", "the sizes"), ("kinds=10 ", "kinds=3 ", "kinds= of the shaders"),
                              ("shadow-52b4cf2=2/40", "none-52b4cf2=2/40", "shaders of a kind"), ("kinds=2 ", "kinds=1 ", "kinds= of the steps"), ("=2/1/7", "=2/18/7", "counted by the card")):
            text = REAL.replace(old, new)
            self.assertNotEqual(text, REAL, old)
            pc = f.read(text)
            self.assertEqual((len(pc["frames"]), pc["broken"], len(pc["impossible"])), (0, 0, 1), new)
            out = "\n".join(f.report("x", pc, 1, 20))
            self.assertIn("left out, its numbers cannot be: ", out)
            self.assertIn(say, out)
            self.assertNotIn("%", out)

    def test_a_number_that_the_report_took_out(self):
        pc = f.read(REAL.replace("scene-a200000-", "scene-<...>-"))
        self.assertEqual((len(pc["frames"]), pc["broken"]), (1, 0))

    def test_as_players_paste(self):
        pc = f.read("\n".join("> `" + line + "`" for line in REAL.splitlines()))
        self.assertEqual((len(pc["frames"]), pc["broken"]), (1, 0))
        pc = f.read(REAL.replace("\n", "\r\n") + REAL)
        self.assertEqual((len(pc["frames"]), pc["twice"], pc["broken"]), (1, 1, 0))  # (One frame: pasted twice, or a report and its log.)


class Table(unittest.TestCase):
    def text(self, *frames, **more):
        return "\n".join(f.report("pc", f.read("".join(frames)), more.get("fight", 1000), more.get("top", 20)))

    def test_mean_of_the_fights(self):
        text = self.text(make(1000), make(2000, crowd=300), make(300))
        self.assertIn("pc: 2 frame(s) of a fight, 1 with fewer than 1000 draws", text)
        self.assertIn("1500 draws (1000 to 2000) in 3 passes, 10 compute steps", text)
        self.assertRegex(text, r"\n  shadow +750  50\.0% +2 +2 +50\.0%\n")
        self.assertRegex(text, r"\n  8192x8192:2048x2048 +750  50\.0% +2 +2\n")
        self.assertRegex(text, r"\n  scene-00000bb-00000cc +100 +6\.7% +200\n  not named +650  43\.3%\n")
        self.assertRegex(text, r"\n  0df4001 +6  60\.0% +50 +0  \(shadow filter\)\n  00000dd +3  30\.0% +\? +3\n  not named +1  10\.0%$")
        self.assertIn("crowd, by its known shaders: 150 draws (10.0%), 3000 people", text)

    def test_draws_with_numbers_from_the_card(self):
        self.assertIn("\n  300 of these draws get their numbers from the card: each counts as 1 index", self.text(make(1000, card=200), make(1000, card=400)))
        self.assertNotIn("from the card:", self.text(make(1000)))

    def test_beside_the_mean_of_the_same_time(self):
        self.assertIn("the frames of the same 30 seconds have 1100 draws on average; the ones looked at here have 1500", self.text("gt-where: first=1 | draws=900 disp=3\ngt-time: n=0\n", make(1000), "gt-where: first=1 | draws=1300 disp=3\n", make(2000)))
        self.assertNotIn("same 30 seconds", self.text(make(1000)))

    def test_cut_frames_are_no_zeros(self):
        text = self.text(make(1000), "\n".join(make(2000).splitlines()[:2]) + "\n")
        self.assertIn("1500 draws (1000 to 2000)", text)
        self.assertRegex(text, r"\n  shadow-00000aa +500  50\.0% +500\n")
        self.assertRegex(text, r"\n  0df4001 +6  60\.0% ")

    def test_top(self):
        self.assertRegex(self.text(make(1000), top=1), r"\n  shadow-00000aa +500  50\.0% +500\n  not named +500  50\.0%\n")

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
        more = ("gt-thread-name: 482133 Sim\ngt-time: n=1620 fps=54.0 avg=18.5 p50=17.9 p95=24.1 p99=33.2 max=61.4 | fights=1 n=1620 fps=54.0 avg=18.5 p50=17.9 p95=24.1 p99=33.2 max=61.4\n"
                "gt-threads: threads=143 cores=5.2/12 | gpu=89 game-482133=71 rest=63\n")
        self.assertEqual(f.read(more + REAL + more), f.read(REAL))
        self.assertEqual((forkwhat.read(fork + more + fork), gtdecide.read(block + more + block), gtwhere.read(block + more + block)), (forkwhat.read(fork + fork), gtdecide.read(block + block), gtwhere.read(block + block)))
        self.assertEqual(forkwhat.read(fork + REAL + fork), forkwhat.read(fork + fork))
        self.assertEqual(gtdecide.read(block + REAL + block), gtdecide.read(block + block))
        self.assertEqual(gtwhere.read(block + REAL + block), gtwhere.read(block + block))


if __name__ == "__main__":
    unittest.main()
