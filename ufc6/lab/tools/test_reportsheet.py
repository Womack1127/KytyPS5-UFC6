#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""Tests of reportsheet.py. python3 test_reportsheet.py"""
import csv
import io
import json
import subprocess
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import reportsheet as r

PC = ("Windows:  Windows 11 24H2 (build 26100)\nCPU:      AMD Ryzen 5 1600 Six-Core Processor (12 threads)\nRAM:      16 GB\nGPU 1:    AMD Radeon(TM) Graphics, 0.5 GB, driver 1.2\n"
      "GPU 2:    NVIDIA GeForce RTX 5060, 8 GB, driver 566.36 (32.0.15.6636)")
OTHER = "CPU:      13th Gen Intel(R) Core(TM) i9-13900KF (32 threads)\nGPU 1:    AMD Radeon RX 7900 XTX, 24 GB, driver 32.0"


def whole(fps, low, fights=6):
    return (f"launcher: whole game: {fights} of 9 windows of 30 seconds are fights | FPS median {fps}, lowest 40, highest 60 | 1% low {low + 1} ms median, {low} ms all fights | main graphics thread 89% | "
            f"1416 draws a frame\ngt-where: first=1 | draws=1900 disp=3 fps=99 looks=5\n")


def old(*windows):
    return "".join(f"gt-where: first=21.9 wait=1 | draws={d} disp=322 fps={f} looks=2670\ngt-cache: x\n" for f, d in windows)


def row(arm="base", version="v1.3.7-test8", measure="", code="0x00000000", install="0123456789abcdef", end="Closed by the player\n", mt="1", more="", pc=PC, start="", ran="600 s"):
    return ["12/31/2026 1:02:03", f"format=1 | launcher={version} | game=PPSA23566 01.006.000 | ran={ran} | exit={code} | install={install} | language=tr | try={arm} | try-n=1 | try-mt={mt}{more} | skipped=0",
            pc, "Summary:  High", measure, start, end]


# The one real row there is (its log's end is made up here).
REAL = row(version="v1.3.7-test7", code="0xC0000005", ran="47 s", end="x\n--- Error ---\nit failed at 0x7ff7a1b21357\n")
REAL[1] += " | resent=1"


class Rows(unittest.TestCase):
    def test_json_and_csv(self):
        rows = [["Timestamp", "Summary", "PC", "Settings", "Measurements", "Start", "End"], REAL, row()]
        text = io.StringIO()
        csv.writer(text).writerows(rows)
        for sheet in (json.dumps(rows), json.dumps(rows[1:]), text.getvalue(), "\ufeff" + text.getvalue()):
            self.assertEqual(r.load(sheet), ([REAL, row()], 0))

    def test_as_the_connector_gives_it(self):
        short = row()[:5]  # Empty cells at the end are not there.
        self.assertEqual(r.load(json.dumps({"range": "'Form responses 1'!A8:G10", "majorDimension": "ROWS", "values": [REAL, short, ["a"]]})), ([REAL, short + ["", ""]], 1))
        for nothing in ({}, {"values": 5}, {"range": "x"}):
            self.assertRaises(ValueError, r.load, json.dumps(nothing))

    def test_no_reports(self):
        self.assertEqual(r.load(json.dumps([REAL, ["a", "b"], 5, ["1", "hello", "", "", "", "", ""], [], [{}] * 7])), ([REAL], 4))
        for bad in ("[1, 2", "{}[", '{"a": 1}'):
            try:
                rows, _ = r.load(bad)
                self.assertEqual(rows, [])
            except ValueError:
                pass

    def test_the_real_one(self):
        g = r.game(REAL)
        self.assertEqual((g["version"], g["arm"], g["mt"], g["ran"], g["pc"], g["end"], g["bad"], g["resent"], g["speed"]),
                         ("v1.3.7-test7", "base", "1", "47 s", "Ryzen 5 1600 + RTX 5060 8 GB", "access violation", True, "1", None))
        self.assertEqual(g["why"], "it failed at #")

    def test_pc_names(self):
        self.assertEqual(r.game(row(pc=OTHER))["pc"], "Core i9-13900KF + RX 7900 XTX 24 GB")
        self.assertEqual(r.game(row(pc=""))["pc"], "? + ?")

    def test_speed(self):
        self.assertEqual(r.speed(whole(54, 35.0)), (54.0, 35.0, 6, True))
        self.assertEqual(r.speed("launcher: whole game: 1 of 2 windows of 30 seconds are fights | FPS median 54, lowest 54, highest 54 | main graphics thread 89% | 1750 draws a frame"), (54.0, None, 1, True))
        self.assertIsNone(r.speed("launcher: whole game: no fight in 3 windows of 30 seconds | FPS median 60, lowest 60, highest 60\n" + old((60, 1900))))
        self.assertEqual(r.speed(old((50, 1900), (40, 1400), (200, 300))), (45.0, None, 2, False))
        self.assertIsNone(r.speed(old((200, 300))))

    def test_ending(self):
        for code, end, want in (("0x00000000", "", ("normal", False)), ("unknown", "Closed by the player\n", ("normal", False)), ("unknown", "x\n", ("not seen", False)), ("0x00000001", "x\n", ("ended from outside", False)),
                                ("0x00000141", "", ("the engine's fatal error", True)), ("0xC0001234", "", ("0xC0001234", True)), ("0x00000000", "--- Fatal Error ---\nx\n", ("error in the log", True))):
            g = r.game(row(code=code, end=end))
            self.assertEqual((g["end"], g["bad"]), want, code + end)

    def test_cause(self):
        self.assertEqual(r.cause("--- Error ---\nfirst\n--- Fatal Error ---\n\nsecond x.cpp:410 at 0x00007ff7a1b2c3d4\nmore\n"), "second x.cpp:410 at #")
        self.assertEqual(r.cause("a\n", "Last words (round 125): an exception\n"), "Last words (round 125): an exception")
        self.assertIsNone(r.cause("no\n"))


class Report(unittest.TestCase):
    def text(self, *rows, least=3):
        return r.report(*r.load(json.dumps(list(rows))), least)

    def test_arms(self):
        rows = [row(measure=whole(f, 30.0)) for f in (50, 52, 54)] + [row("desc", measure=whole(f, 28.0)) for f in (55, 57, 59)] + [row("check", measure=whole(f, 33.0)) for f in (51, 49, 47)] + [row("draw", measure=whole(70, 20.0))]
        text = self.text(*rows)
        self.assertIn("  Ryzen 5 1600 + RTX 5060 8 GB, v1.3.7-test8, Multi-thread rendering on\n    base  3 game(s), 3 with fights: 52 FPS, 1% low 30.0 ms\n"
                      "    desc  3 game(s), 3 with fights: 57 FPS, 1% low 28.0 ms - +9.6% against base\n"
                      "    check 3 game(s), 3 with fights: 49 FPS, 1% low 33.0 ms - -5.8% against base, but the games overlap: it may be chance\n"
                      "    draw  1 game(s), 1 with fights: 70 FPS, 1% low 20.0 ms - too few games to say (3 of each are needed)\n", text)
        self.assertIn("- +34.6% against base", self.text(*rows, least=1))

    def test_not_mixed(self):  # Another version, other settings and another PC are tables of their own.
        text = self.text(row(measure=whole(50, 30.0)), row(mt="0", measure=whole(40, 30.0)), row(version="v1.3.7-test9", measure=whole(60, 30.0)), row(install="fedcba9876543210", measure=whole(70, 30.0)))
        self.assertEqual(text.count("    base  1 game(s), 1 with fights"), 4)
        self.assertIn("RTX 5060 8 GB [0123]", text)
        self.assertIn("RTX 5060 8 GB [fedc]", text)

    def test_test_7_draw(self):
        text = self.text(*[row("draw", "v1.3.7-test7", old((90, 1500)))] * 4, *[row(version="v1.3.7-test7", measure=old((50, 1900)))] * 3)
        self.assertNotIn("90", text)
        self.assertIn("* 4 game(s) with try=draw of test 7: that engine left out draws into shadow maps", text)
        self.assertIn("    draw  4 game(s), 0 with fights (test 7: left out, see *)\n", text)
        self.assertIn("~50", text)
        self.assertIn("90", self.text(row("draw", measure=old((90, 1500)))))  # A later version is not left out.

    def test_bad_ends(self):
        crash = "--- Error ---\nvkQueueSubmit failed 0x%x\n"
        text = self.text(row(code="0xC0000005", end=crash % 0x7ff7a1b21357), row(code="0xC0000005", end=crash % 0x7ff7a1b2ffff, pc=OTHER), row(code="0xC0000005", end="x\n"), row(), REAL)
        self.assertIn("Games that ended badly: 4\n  2 x 0xC0000005 (access violation): vkQueueSubmit failed #\n", text)
        self.assertIn("  1 x 0xC0000005 (access violation): no error in the log\n", text)
        self.assertIn("access violation (sent again, 1 time(s) shorter)", text)

    def test_test_rows(self):
        test = row()
        test[1] = "TEST " + test[1]
        self.assertTrue(self.text(test, row(), ["x"]).startswith("1 game(s), 1 test row(s) left out, 1 row(s) that are no report\n"))
        self.assertEqual(self.text(test), "0 game(s), 1 test row(s) left out\n")
        self.assertIn("no game had one of the arms", self.text(row("none")))

    def test_nobody_writes_into_our_window(self):
        self.assertNotIn("\x1b", self.text(row(arm="base\x1b[31m", code="0xC0000005", end="--- Error ---\n\x1b]0;x\x07\n")))

    def test_a_slow_pc_after_a_restart(self):
        heavy = ("launcher: no 30 seconds of this run count as evidence (2 few draws, 1 no core, 9 not the limit), these are the heaviest\n"
                 "gt-where: first=20.0 wait=40.0 cpu=66 | regs=5.0 | idle=27 card=1.0 | draws=4700 disp=800 fps=24 looks=1000\ngt-fork: s=30.0 frames=700 draws=3290000 workers=%s | now=1/1 all=5\n\n"
                 "Long frames: 210 in play, 12 while loading\nhitch: frame 5 took 900 ms: draws=4000 x\n\ngt-where: first=21.0 wait=40.0 cpu=57 | regs=5.0 | draws=4600 disp=700 fps=20 looks=900\n")
        twice = PC.replace("AMD Radeon(TM) Graphics, 0.5 GB, driver 1.2", "NVIDIA GeForce RTX 5060, 8 GB, driver 566.36 (32.0.15.6636)")
        one = row(version="v1.3.7-test7", code="unknown", end="x\n", measure=heavy % "1 off=1 given=0", pc=twice)
        one[0], one[1], one[3] = "31/12/2026 09:56:27", one[1].replace("skipped=0", "skipped=3"), "settings as they are now; the launcher was restarted since that game\nSummary:  x"
        text = self.text(one)
        self.assertRegex(text, r"\n  31/12/2026 09:56:27  Ryzen 5 1600 \+ RTX 5060 8 GB  v1\.3\.7-test7  base  on, idle  600 s  not seen, launcher restarted  ~22 +- +2 x 30 s \(heaviest\), no evidence  4700 +66% +210\n")
        self.assertIn("  3 more game(s) of these PCs sent no report", text)
        self.assertIn("  launcher restarted: that row's settings", text)
        text = self.text(row(version="v1.3.7-test7", measure=heavy.split("\n", 1)[1] % "2 off=0 given=1500000"))
        self.assertRegex(text, r"  base  on  600 s  normal  ~22 +- +2 x 30 s \(heaviest\) +4700 ")
        for no in ("no evidence", "restarted", "sent no report"):
            self.assertNotIn(no, text)

    def test_locked(self):
        self.assertIn("switched off for good there: draw:diff\n", self.text(row(more=" | try-locked=draw:diff")))

    def test_program(self):
        run = lambda *a, text="": subprocess.run([sys.executable, "-I", str(HERE / "reportsheet.py"), *a], input=text, capture_output=True, text=True)
        got = run("-", "--min", "1", text=json.dumps([REAL, row(measure=whole(54, 35.0))]))
        self.assertEqual((got.returncode, got.stderr), (0, ""))
        self.assertRegex(got.stdout, r"v1\.3\.7-test8  base  on  600 s  normal +54 +35\.0 ms  6 x 30 s \(all\) *\n")
        self.assertEqual((run().returncode, run("-", text="[1").returncode), (2, 1))


if __name__ == "__main__":
    unittest.main()
