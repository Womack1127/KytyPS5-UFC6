#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""Tests of forkwhat.py, and of the rows that gtwhere.py makes of the same lines. python3 test_forkwhat.py"""
import subprocess
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import forkwhat as f
import gtdecide as d
import gtwhere as g

# 100 frames of 2,000 draws, with round numbers. Every expected value below is worked out by hand from these.
FIRST = ("gt-fork: s=2.0 frames=100 draws=200000 workers=2 off=0 given=60000 | now=70000/72000 third=90000/93000 quarter=100000/103000 fifth=110000/114000 | short=4000/6000 "
         "label=500/8000 flush=40/2000 compute=7/1000 other-draws=3/30 wait=0/0 write=0/0 buffer=9/0 state=0/0 rest=100 | sync=12000 sync-compute=14000 all=16000")
SECOND = ("gt-fork2: handed=1000/60000 kept=700/40000 | dropped=200/14000 drop-not-started=120/8000 drop-look-up=50/4000 drop-submit=10/500 drop-command=20/1500 "
          "| runs-short=400/100 late-short=70/2000 runs-middle=300/60 late-middle=30/2500 runs-long=300/40 late-long=20/3500 | again=5000/3000 again-times=150/140 again-held=7/90 redone=6000/4000 "
          "no-first=10 no-second=90 no-both=20 ready=2500 | stopped=100/6000 stop-texel=50/3000 stop-texel-start=30/2000 stop-program=20/1000 "
          "| never-began=30/110 began=5.0/20 began-second=6.0/30 first=40/120 first-second=70/150 cost-ns=6000/4000 | join-ms=70/40 guard-ms=5 last=100/300 "
          "| work-ms=1000 replay-ms=80/120 ahead-ms=100 replayed=100000/200000 copyKiB=20000 both-prepared=1000")
TWO = FIRST + "\n" + SECOND + "\n"
REAL = (HERE / "testdata" / "gt-fork.txt").read_text(encoding="utf-8")  # fork_runs_tests gains


def rows(text):
    return {what: (draws, note) for _, what, draws, note in f.ceilings(f.add_up(f.read(text)["fork"]))[0]}


class Lines(unittest.TestCase):
    def test_whole(self):
        pc = f.read("x\n" + TWO)
        self.assertEqual((len(pc["fork"]), pc["broken"]), (1, 0))
        self.assertEqual(pc["fork"][0]["label"], (500.0, 8000.0))
        self.assertEqual(pc["fork"][0]["first-us"], (40.0, 120.0))

    def test_the_engines_own_text(self):
        pc = f.read(REAL)
        self.assertEqual((len(pc["fork"]), pc["broken"]), (2, 0))

    def test_not_whole(self):
        for bad in (FIRST[:200] + "\n" + SECOND, FIRST + "\n" + SECOND[:300], FIRST + "\n", SECOND + "\n", TWO.replace("sync=12000", "sync=12x"), TWO.replace(" label=500/8000", ""),
                    TWO.replace("flush=40", "x\\y=1 flush=40"), TWO.replace("began=5.0/20", "began=5.0/20 began=5.0/20"), TWO.replace(" again-times=150/140", ""), TWO.replace(" both-prepared=1000", "")):
            pc = f.read(bad)
            self.assertEqual(len(pc["fork"]), 0, bad)
            self.assertGreater(pc["broken"], 0, bad)

    def test_two_pairs_do_not_mix(self):  # The second line of one 30 seconds is lost: the next one's is not taken for it.
        pc = f.read(FIRST + "\n" + TWO)
        self.assertEqual((len(pc["fork"]), pc["broken"]), (1, 1))

    def test_contradictions(self):
        for old, new in (("given=60000", "given=90000"), ("kept=700/40000", "kept=700/30000"), ("dropped=200/14000", "dropped=201/14000"), ("stop-texel=50/3000", "stop-texel=50/2999"), ("runs-long=300/40", "runs-long=300/90"), ("runs-long=300/40", "runs-long=200/40"),
                         ("draws=200000", "draws=39000"), ("all=16000", "all=11000"), ("frames=100", "frames=0"), ("redone=6000/4000", "redone=6000/6001")):
            pc = f.read(TWO.replace(old, new))
            self.assertEqual((len(pc["fork"]), pc["broken"]), (0, 1), new)

    def test_a_hand_over_across_the_edge(self):  # Counters are read while they are written.
        self.assertEqual(len(f.read(TWO.replace("kept=700/40000", "kept=699/39872"))["fork"]), 1)

    def test_no_price(self):
        pc = f.read(TWO.replace("began=5.0/20 began-second=6.0/30 first=40/120 first-second=70/150 cost-ns=6000/4000", "began=?/? began-second=?/? first=?/? first-second=?/? cost-ns=?/?"))
        text = f.report(["a"], [pc], 1500)
        self.assertIn(" / -", text)
        self.assertNotIn("a draw costs", text)


class Ceilings(unittest.TestCase):
    def test_by_hand(self):
        r = rows(TWO)
        want = {"2 workers, the thread keeps a third": 20000, "3 workers, it keeps a quarter": 30000, "4 workers, it keeps a fifth": 40000, "today's shares, 512 draws at a time": 2000,
                "4 workers and 512 draws at a time": 44000, "runs of 17 to 24 draws, too": 6000, "runs of 2 to 16 draws, too": 4000, "runs go on over labels": 8000,
                "runs go on over flushes": 2000, "over labels, flushes, waits, writes": 12000, "over everything but a flip": 16000, "workers never stop at a draw": 6000,
                "the thread disturbs no worker": 4500,  # look-up and submit, not not-started, not command
                "a worker goes on where a picture only begins": 2000, "other threads' commands wait": 1500,
                "runs go on over compute steps": 1000, "over steps, labels, flushes, ...": 14000, "draws that were done twice": 6000, "draws prepared twice": 1000,
                "reading packets for the registers": None, "hand over the rest again": 5000, "keep the half that is done": 4000, "start the workers earlier": 8000}
        self.assertEqual({k: v[0] for k, v in r.items()}, want)
        self.assertEqual(r["workers never stop at a draw"][1], "texel 1.5% (50 times), texel-start 1.0% (30 times), program 0.5% (20 times)")
        self.assertIn("3000 packets, 2000 us a frame", r["reading packets for the registers"][1])

    def test_text(self):
        text = f.report(["a.log"], [f.read(TWO)], 1500)
        for line in ("1  2 workers, the thread keeps a third        200 / 10.0% / 800", "6  hand over the rest again                      50 / 2.5% / 200",
                     "5  draws that were done twice                      60 / 3.0% / -", "of them 1.2% of all draws", "120 hand-overs: first late 10, second 90, both 20", "keep the half that is done 40 / 2.0% / 160", "draws of a hand-over: 60 on average, 70 of one that is thrown away",
                     "the first worker in 3% of the hand-overs, the second in 11%. The next times are only of those that did begin", "Not in it: 7 hand-overs in which a worker was held",
                     "Each is the first reason only and a ceiling for its repair", "a worker that had finished or not begun is free at once, the next draw changes nothing",
                     "hand-overs 1000 (10.0 a frame), thrown away 20%, cut short 10%", "own draws 25%, reading ahead 5%, done and waiting for the thread 2%",
                     "the first worker 80 us, the second 120 us, 300 packets", "waits 100 us at the join of a hand-over that stands and 200 us at one that is thrown away, 1150 us a frame in all",
                     "the first worker 100 times, the second 300 times", "25 to 63 draws 25% of 400, 64 to 127 20% of 300, more 13% of 300",
                     "the draws lost by them: not-started 57%, look-up 29%, command 11%, submit 4%",
                     "the second worker, from the wake-up to its first own draw: half within 70 us, 90 of 100 within 150 us (to its start: 6 and 30)",
                     "200 us a frame off the thread, and its 1.5 joins a frame cost about 150 us at today's wait: 50 us left",
                     "a draw costs 6.0 us on a worker, 4.0 us on the thread"):
            self.assertIn(" ".join(line.split()), " ".join(text.split()))

    def test_windows_add_up(self):
        double = f.report(["a"], [f.read(TWO + TWO)], 1500)
        self.assertIn("200 / 10.0% / 800", double)
        self.assertIn("2 times 30 s", double)

    def test_windows_of_one_report(self):  # Three windows of one game, as field 4 of a report has them: one PC, and each window by itself.
        where = "gt-where: first=21.9 wait=18.8 cpu=89 | regs=8.1 tests=1.1 find=8.6 start=1.3 cache=38 record=9.4 events=13 fork=1.3 | idle=9.0 card=0.7 upload=2.6 join=4.6 cap=0.0 other=1.8 | draws=2000 disp=322 fps=50 looks=2670\n"
        lighter = TWO.replace("draws=200000", "draws=160000").replace("s=2.0", "s=1.6")
        report = where + TWO + "core reserve: 6 physical cores\n\nLong frames: 1 in play\n\n" + where + TWO + where + lighter
        pc = f.read(report)
        self.assertEqual((len(pc["fork"]), pc["broken"]), (3, 0))
        text = f.report(["a"], [pc], 1500)
        self.assertIn("a: 3 times 30 s of fights", text)
        self.assertNotIn("all PCs", text)
        self.assertIn("2000, 50: 20%, 7%, 45% / 50% / 55%; 2000, 50: 20%, 7%, 45% / 50% / 55%; 1600, 62: 25%, 9%, 56% / 62% / 69%", text)
        self.assertEqual(g.sum_up(g.read(report), 1500)["lines"], 3)
        self.assertEqual(d.read(report)["refused"], {})  # (gtdecide.py needs whole windows. It does not call these damaged.)

    def test_all_pcs(self):  # Each PC counts the same: 10% and 20% are 15%.
        other = TWO.replace("third=90000/93000", "third=110000/113000").replace("quarter=100000", "quarter=110000")
        text = f.report(["a", "b"], [f.read(TWO + TWO + TWO), f.read(other)], 1500)
        line = next(x for x in text.splitlines() if "keeps a third" in x)
        self.assertEqual(line.split()[-15:], "200 / 10.0% / 800 400 / 20.0% / 1600 300 / 15.0% / 1200".split())
        self.assertIn("all PCs", text)

    def test_workers_switched_off(self):
        off = TWO.replace("workers=2 off=0 given=60000", "workers=1 off=1 given=0").replace("handed=1000/60000 kept=700/40000", "handed=0/0 kept=0/0").replace("dropped=200/14000", "dropped=0/0")
        off = off.replace("stopped=100/6000", "stopped=0/0")
        for part in ("drop-not-started=120/8000 ", "drop-look-up=50/4000 ", "drop-submit=10/500 ", "drop-command=20/1500 ", "stop-texel=50/3000 ", "stop-texel-start=30/2000 ", "stop-program=20/1000 "):
            off = off.replace(part, "")
        off = off.replace("runs-short=400/100", "runs-short=0/0").replace("runs-middle=300/60", "runs-middle=0/0").replace("runs-long=300/40", "runs-long=0/0")
        pc = f.read(TWO + off)
        self.assertEqual((len(pc["fork"]), pc["broken"]), (2, 0))
        text = f.report(["a"], [pc], 1500)
        self.assertIn("left out: 1 times 30 s in which the workers were switched off", text)
        self.assertIn("200 / 10.0% / 800", text)  # As without that one.
        self.assertIn("draws given 30.0%, kept 20.0%", text)
        self.assertIn("nothing is left to work with", f.report(["a"], [f.read(off)], 1500))
        self.assertIn("30.0%", g.report(["a"], [g.sum_up(g.read(TWO + off), 1500)]))

    def test_no_word_too_strong(self):
        text = f.report(["a"], [f.read(TWO)], 1500)
        self.assertIn("before any loss", text)
        for word in ("cannot become more", "at most", "the most"):
            self.assertNotIn(word, text)
        self.assertNotIn("cannot become more", f.__doc__)

    def test_menus_do_not_count(self):
        text = f.report(["a"], [f.read(TWO)], 2500)
        self.assertNotIn("Draws in reach", text)
        self.assertIn("There are 1 with fewer than 2500 draws a frame", text)


# The lines of a player's log of test version 6 (Ryzen 5 1600, RTX 5060), as they are.
OLD = """fork-draws: forks=3209 worker-draws=124247 gpu-thread-draws=257305 whole-runs=2350 wait=427.9 ms stamps-moved=0 dropped-forks=649 dropped-draws=5310 fed=1237300 left=200 taken-back=8808 forks2=3209 worker2-draws=61577 dropped2=37 | stops: gpu command=71 end=2350 in-flight prune=46 buffer create=2 worker not started=417 texel buffer=160 image lookup=128 program lookup=27 worker waits=7 buffer upload=1 | not forked (draws in such runs 16887): gpu command=72 submit=319
fork-runs: s=5.0 frames=224 draws=408489 gpu-thread=284242 workers-kept=124247 thrown-away=5310 | min-run=25 long-enough=340967 long-missed=76 could-fork=164686 | not-forkable: draw-auto=25160 draw-indirect-multi=1120 | runs(count/draws): 1=27482/27482 2-7=753/2615 8-23=1028/10973 24-31=13/330 32-63=552/24504 64+=2646/316305 | ended-by(runs/draws-in-short-runs): release-mem=32159/40341 end-of-submission=315/825 | end
"""


class OldLogs(unittest.TestCase):
    def test_version_6(self):
        pc = f.read(OLD)
        self.assertEqual(pc["broken"], 0)
        text = f.report(["old"], [pc], 1500)
        self.assertNotIn("Draws in reach", text)  # Nothing is said that only the new lines can tell.
        self.assertIn("what the changes could reach is not known (?). They come with test version 7.", text)
        self.assertIn("workers kept 30.4%, done and thrown away 1.3%", text)
        self.assertIn("would give 40.3% (could-fork)", text)
        self.assertIn("release-mem 9.9%, end-of-submission 0.2%", text)
        self.assertIn("649 of 3209 hand-overs were thrown away", text)

    def test_beside_a_new_one(self):
        text = f.report(["old", "new"], [f.read(OLD), f.read(TWO)], 1500)
        self.assertIn("Draws in reach", text)
        self.assertNotIn("all PCs", text)

    def test_nothing(self):
        self.assertIn("not known", f.report(["x"], [f.read("")], 1500))


class GtWhere(unittest.TestCase):
    def test_rows(self):
        text = g.report(["a"], [g.sum_up(g.read(TWO), 1500)])
        for row, value in (("  today's shares would give", "35.0%"), ("  draws handed over", "30.0%"), ("    kept", "20.0%"), ("    thrown away with the hand-over", "7.0%"),
                           ("    left by a worker", "3.0%"), ("  done by workers for nothing", "3.0%")):
            self.assertIn("%-34s%14s" % (row, value), text)

    def test_without(self):
        text = g.report(["a"], [g.sum_up(g.read(OLD), 1500)])
        self.assertNotIn("draws handed over", text)
        self.assertEqual(g.read(FIRST)["broken"], 1)


class Program(unittest.TestCase):
    def test_run(self):
        out = subprocess.run([sys.executable, str(HERE / "forkwhat.py"), "-"], input=REAL + OLD, capture_output=True, text=True, check=True).stdout
        self.assertIn("2 times 30 s of fights", out)
        self.assertIn("older lines", out)
        self.assertEqual(subprocess.run([sys.executable, str(HERE / "forkwhat.py")], capture_output=True).returncode, 2)


if __name__ == "__main__":
    unittest.main()
