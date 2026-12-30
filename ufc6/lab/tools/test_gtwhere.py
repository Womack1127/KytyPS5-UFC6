#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""Tests of gtwhere.py: python3 test_gtwhere.py"""

import subprocess
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gtwhere as g


def where(first=26.0, wait=4.2, draws=3884, looks=19960, cpu="95", cap="0.0", upload="0.9"):
    return (f"gt-where: first={first} wait={wait} cpu={cpu} | regs=10 tests=3.0 find=12 start=4.1 cache=41 record=8.1 events=7.6 fork=1.0 | "
            f"idle=0.5 card=2.8 upload={upload} join=0.9 cap={cap} other=0.1 | draws={draws} disp=820 fps=57 looks={looks}\n")


def cache(total="41.2", targets="5.0", textures="9.1", views="0.9", buffers="17.4", bda="3.3", pipeline="3.0", rest="2.5", buf="9412/8105", pso="3392/3240"):
    return (f"gt-cache: cache={total} targets={targets} textures={textures} views={views} buffers={buffers} bda={bda} pipeline={pipeline} rest={rest} | "
            f"buf={buf} vtx=3120 tex=5210/4822 rt=2301/1650 pso={pso}\n")


def buffers(all="17.4", rng="0.4", miss="0.8", make="0.1", slow="3.4", written="2.0", vi="0.6", reasons="map=610 dead=2.0 back=40 both=30 new=178 void=0.0"):
    return (f"gt-buffers: all={all} range={rng} miss={miss} make={make} slow={slow} written={written} vi={vi} | {reasons} maps=36 slows=790 vis=75 made=0.3/0.1 "
            "gone=0.2 newKiB=120\n")


def draw(record="8.1", bind="5.1", cmds="3.0", regs="130"):
    return (f"gt-draw: record={record} bind={bind} cmds={cmds} | refused none=12 regs={regs} slots=4.0 images=10 tick=8.0 gc=0.1 clear=2.0 off=0.0 | "
            "color missed=166 last8=120 stale=3.0\n")


def stops(n="212", r=12.0, s="197", hits="190/2100", vertex="7600", looked="1.9"):
    return (f"gt-stops: stops={n} | regs=8901 stops={r} queue=12/340 card=3.0/77 | vertex={vertex} stops=3.1 queue=3.1/20 card=0.0/5.5 | "
            f"shader=52k stops={s} queue={hits} card=60/900 | writes=1640 by-address=1.2 looked={looked}\n")


def runs(kept=100000, flush=300000, draws=1165200):
    return (f"fork-runs: s=5.0 frames=300 draws={draws} gpu-thread={draws - kept} workers-kept={kept} thrown-away=120 | min-run=25 long-enough=400000 "
            f"long-missed=1000 could-fork=200000 | not-forkable: draw-auto=300 | runs(count/draws): 1=900/900 2-7=100/400 | "
            f"ended-by(runs/draws-in-short-runs): dispatch=2000/50000 cs-flush=900/{flush - 1000} acquire-mem=30/1000 | end\n")


CORES6, CORES8 = "core reserve: 6 physical cores, 6 fast: gpu=1 spec=1 worker=0\n", "core reserve: 8 physical cores, 8 fast: gpu=1 spec=1 worker=1\n"


def one(text, fight=2000):
    return g.sum_up(g.read(text), fight)


def letters(*pcs):
    return g.verdict(g.rules(list(pcs)))[0]


class Lines(unittest.TestCase):
    def test_numbers(self):
        p = one("[12:00] " + where() + stops() + runs())
        self.assertEqual((p["lines"], p["stop_lines"], p["run_lines"], p["broken"]), (1, 1, 1, 0))
        self.assertEqual((p["first"], p["wait"], p["find"], p["other"], p["fps"]), (26.0, 4.2, 12.0, 0.1, 57.0))
        self.assertAlmostEqual(p["stops"], 212.0)
        self.assertEqual(tuple(round(p[n], 6) for n in ("stops_regs", "stops_vertex", "stops_shader", "by_address")), (12.0, 3.1, 197.0, 1.2))
        self.assertAlmostEqual(p["hits_queue"], 12.0 + 3.1 + 190.0)
        self.assertAlmostEqual(p["hits_queue_page"], 340.0 + 20.0 + 2100.0)
        self.assertAlmostEqual(p["hits_card"], 63.0)
        self.assertAlmostEqual(p["hits_card_page"], 77.0 + 5.5 + 900.0)
        self.assertAlmostEqual(p["tables"], 8901.0 + 7600.0 + 52000.0)
        self.assertAlmostEqual(p["off"], 0.8)
        self.assertAlmostEqual(p["kept"], 100000 * 100 / 1165200)
        self.assertAlmostEqual(p["flush"], 300000 * 100 / 1165200)

    def test_menus_do_not_count(self):
        p = one(where(first=60.0, draws=300) + stops(n="5000") + where() + stops() + runs(draws=6000, kept=0, flush=1000))
        self.assertEqual((p["lines"], p["stop_lines"], p["run_lines"]), (1, 1, 0))
        self.assertEqual(p["first"], 26.0)
        self.assertAlmostEqual(p["stops"], 212.0)
        self.assertIsNone(p["kept"])

    def test_weights(self):
        p = one(where(first=10.0, looks=10000) + where(first=40.0, looks=5000))
        self.assertAlmostEqual(p["first"], 20.0)

    def test_stops_without_their_line_in_front(self):
        self.assertEqual(one(stops())["stop_lines"], 1)
        self.assertEqual(one(stops(vertex="600"))["stop_lines"], 0)

    def test_no_write_log(self):
        text = where() + ("gt-stops: stops=? | regs=8901 stops=? queue=?/? card=3.0/77 | vertex=7600 stops=? queue=?/? card=0.0/5.5 | shader=52k stops=? "
                          "queue=?/? card=60/900 | writes=? by-address=? looked=1.9\n")
        p = one(text)
        self.assertIsNone(p["stops"])
        self.assertIsNone(p["hits_queue"])
        self.assertAlmostEqual(p["hits_card"], 63.0)
        self.assertIn("not known", g.report(["a"], [p]))

    def test_broken_lines(self):
        p = one(where()[:80] + "\n" + where() + stops()[:-20] + "\ngt-where: first=$(rm -rf /) wait=1 cpu=2\n")
        self.assertEqual((p["lines"], p["stop_lines"], p["broken"]), (1, 0, 3))

    def test_split_of_cache(self):
        """Lines of test version 7: the gt-cache line belongs to the gt-where line in front of it."""
        p = one("[12:00] " + where() + "[12:00] " + cache() + stops())
        self.assertEqual((p["lines"], p["split_lines"], p["stop_lines"], p["broken"]), (1, 1, 1, 0))
        self.assertEqual([p[n] for n in g.PARTS], [5.0, 9.1, 0.9, 17.4, 3.3, 3.0, 2.5])
        self.assertEqual([p[n] for n in g.COUNTS], [9412, 8105, 3120, 5210, 4822, 2301, 1650, 3392, 3240])
        self.assertEqual(p["cache"], 41.0)
        self.assertAlmostEqual(p["stops"], 212.0)  # The gt-stops line behind it still finds its fight.
        self.assertAlmostEqual(p["ns_buffer"], 0.174 * 1e9 / 57 / (9412 + 3120))
        self.assertAlmostEqual(p["ns_pipeline"], 0.030 * 1e9 / 57 / (3392 + 820))
        text = g.report(["a"], [p])
        self.assertIn("  buffers                                  17.4%", text)
        self.assertRegex(text, r"\n    by the short way +8105\.0\n")
        self.assertRegex(text, r"  for each buffer +243\.6 ns")

    def test_version_6(self):
        """Without gt-cache lines nothing is new: no rows, nothing broken, the same numbers."""
        p = one(CORES6 + (where() + stops()) * 3 + runs())
        self.assertEqual((p["lines"], p["split_lines"], p["broken"], p["cache"]), (3, 0, 0, 41.0))
        self.assertIsNone(p["buffers"])
        text = g.report(["a"], [p])
        self.assertNotIn("short way", text)
        self.assertIn("caches                                     41.0%", text)
        both = g.report(["old", "new"], [p, one(where() + cache() + stops())])
        self.assertIn("  buffers                                      ?         17.4%", both)

    def test_split_weights_and_menus(self):
        menu = where(draws=300) + cache(buffers="39.0", targets="0.0", textures="0.0", views="0.0", bda="0.0", pipeline="0.0", rest="2.2")
        p = one(menu + where(looks=10000) + cache() + where(looks=30000) + cache(buffers="13.4", textures="13.1") + where())
        self.assertEqual((p["lines"], p["split_lines"], p["broken"]), (3, 2, 0))
        self.assertAlmostEqual(p["buffers"], 14.4)
        self.assertEqual(one(where(cpu="33") + cache())["split_lines"], 0)  # Refused with its gt-where line.

    def test_paste_sorted_by_name(self):
        """Three lines of one name, then three of the other: they are paired in their order, if their cache= fits."""
        p = one(where() + where(looks=10) + stops() + cache() + cache(buffers="16.4", rest="3.5"))
        self.assertEqual((p["split_lines"], p["broken"]), (2, 0))
        self.assertAlmostEqual(p["buffers"], (17.4 * 19960 + 16.4 * 10) / 19970)
        self.assertEqual(one(where() + cache(total="22.0", buffers="0.0", rest="0.7"))["broken"], 1)

    def test_split_behind_a_cut_line(self):
        """Its own gt-where line is not whole: it must not go to an older one that happens to fit, such as one of version 6."""
        p = one(where() + stops() + where()[:80] + "\n" + cache() + stops() + where() + cache(buffers="16.4", rest="3.5"))
        self.assertEqual((p["lines"], p["split_lines"], p["broken"]), (2, 1, 2))
        self.assertAlmostEqual(p["buffers"], 16.4)

    def test_broken_split(self):
        for bad in (cache()[:-20] + "\n", cache(buffers="$(ls)"), cache(buffers="1.4"), cache() * 2, cache()[:60] + "\n" + cache()[60:]):
            p = one(where() + bad + stops())
            self.assertEqual((p["lines"], p["stop_lines"], p["broken"]), (1, 1, 1), bad)
        self.assertEqual(one(cache())["broken"], 1)  # Without its gt-where line.

    def test_buffers_and_draw(self):
        """All five lines of test version 7."""
        p = one("[12:00] " + where() + "[12:00] " + cache() + "[12:00] " + buffers() + "[12:00] " + draw() + stops())
        self.assertEqual((p["lines"], p["split_lines"], p["buffer_lines"], p["draw_lines"], p["stop_lines"], p["broken"]), (1, 1, 1, 1, 1, 0))
        self.assertEqual([p[n] for n in g.BUFFER_FIELDS], [0.4, 0.8, 0.1, 3.4, 2.0, 0.6, 610, 2, 40, 30, 178, 0, 36, 790, 75, 0.3, 0.1, 0.2, 120])
        self.assertEqual([p[n] for n in g.DRAW_FIELDS], [5.1, 3.0, 12, 130, 4, 10, 8, 0.1, 2, 0, 166, 120, 3])
        self.assertAlmostEqual(p["b_rest"], 17.4 - 7.3)
        self.assertAlmostEqual(p["stops"], 212.0)
        text = g.report(["a"], [p])
        self.assertRegex(text, r"\n    misses: pushed out, back +40\.0\n")
        self.assertRegex(text, r"\n    misses: both of these +30\.0\n")
        self.assertRegex(text, r"\n    map changes seen, in 30 s +36\.0\n")
        self.assertRegex(text, r"\n    of them in the last 8 +120\.0\n")
        for _, key, _ in g.ROWS:
            self.assertIn(key, p)

    def test_older_logs(self):
        """Test version 6, and the first form of version 7 with gt-cache only: no rows of the new lines, nothing broken."""
        for text in (where() + stops(), where() + cache() + stops()):
            p = one(text * 3)
            self.assertEqual((p["lines"], p["buffer_lines"], p["draw_lines"], p["broken"]), (3, 0, 0, 0))
            self.assertNotIn("pushed out", g.report(["a"], [p]))
            self.assertNotIn("last 8", g.report(["a"], [p]))
        both = g.report(["old", "new"], [one(where() + stops()), one(where() + cache() + buffers() + draw() + stops())])
        self.assertRegex(both, r"\n  up to the descriptors +\? +5\.1%\n")

    def test_new_lines_find_their_own(self):
        """Weighted as the others, each with its own gt-where line; a paste sorted by name; one that belongs to none."""
        a, b = where(looks=10000) + cache() + buffers() + draw(), where(looks=30000) + cache() + buffers(slow="5.4") + draw(regs="10")
        p = one(a + b)
        self.assertAlmostEqual(p["b_slow"], (3.4 + 3 * 5.4) / 4)
        self.assertAlmostEqual(p["d_regs"], (130 + 3 * 10) / 4)
        q = one("".join(sorted((a + stops() + b + stops()).splitlines(True), key=lambda l: ("gt-where", "gt-stops", "gt-cache", "gt-buffers", "gt-draw").index(l.split(":")[0]))))
        self.assertAlmostEqual(q["b_slow"], p["b_slow"])
        self.assertEqual(q["broken"], 0)
        self.assertEqual(one(where() + cache() + buffers(all="12.0") + draw(record="3.0", bind="2.0", cmds="1.0"))["broken"], 2)
        self.assertEqual(one(where()[:80] + "\n" + cache() + buffers() + draw() + where() + cache() + buffers() + draw())["broken"], 4)

    def test_broken_new_lines(self):
        for bad in (buffers()[:-20] + "\n", buffers(slow="$(ls)"), buffers(slow="33.4"), buffers() * 2, draw()[:-9] + "\n", draw(bind="6.1"), draw() * 2, draw(regs="-1")):
            keep = (buffers() if "gt-draw" in bad else "")
            p = one(where() + cache() + keep + bad + stops())
            self.assertEqual((p["lines"], p["stop_lines"], p["broken"]), (1, 1, 1), bad)

    def test_empty(self):
        p = one("nothing here\n")
        self.assertIsNone(p["first"])
        self.assertIn("x has 0 good gt-where line(s) of a fight; 3 are needed", g.report(["x"], [p]))
        self.assertEqual(letters(p), "o")


class Rules(unittest.TestCase):
    def test_split(self):
        def pc(cores=CORES8, lines=3, last=stops(), **kw):
            return one(cores + (where(**kw) + last) * lines + runs())
        self.assertEqual(letters(pc(), pc(), pc(CORES6, first=21.0)), "A")
        self.assertEqual(letters(pc(), pc(CORES6)), "o")  # Two PCs.
        self.assertEqual(letters(pc(), pc(), pc()), "o")  # None with 6 cores.
        self.assertEqual(letters(pc(), pc(lines=2), pc(CORES6)), "o")  # Two lines on one.
        self.assertEqual(letters(pc(), pc(), pc(), pc(CORES6, lines=2)), "o")
        self.assertEqual(letters(pc(), pc(), pc(CORES6, first=19.9)), "n")
        self.assertEqual(letters(pc(), pc(), pc(CORES6, last=stops(n="1100"))), "n")
        self.assertEqual(letters(pc(), pc(), pc(CORES6, last=stops(n="12k"))), "n")
        self.assertEqual(letters(pc(), pc(), pc(CORES6, last="")), "o")  # Without gt-stops lines.
        self.assertIn("missing for rule A: 2 more PC(s) with 3 good lines of fights, one with 6 cores.", g.report(["a", "b"], [pc(), pc(CORES6, lines=1)]))
        self.assertNotIn("missing", g.report(["a", "b", "c"], [pc(), pc(), pc(CORES6)]))

    def test_no_core(self):
        """A line whose thread had no core is refused, and does not count as one of the three."""
        self.assertEqual(one(where(cpu="82"))["lines"], 1)  # 85% of 95.8 is 81.4.
        p = one(where(cpu="81", first=60.0) + where() * 2)
        self.assertEqual((p["lines"], p["refused"], p["first"]), (2, 1, 26.0))
        self.assertIn("x: 1 line(s) refused", g.report(["x"], [p]))
        self.assertEqual(one(where(cpu="60", wait=30.0))["lines"], 1)
        self.assertEqual(one(where(cpu="?"))["lines"], 1)
        good = one(CORES6 + (where() + stops()) * 3 + runs())
        starved = one(CORES8 + (where(cpu="33") + stops()) * 3 + runs())
        self.assertEqual(letters(good, good, starved), "o")

    def test_waits(self):
        self.assertEqual(letters(one(CORES8 + where() + stops()), one(CORES6 + where(wait=26.0) + stops())), "N")

    def test_workers_have_the_draws(self):
        p = one(CORES8 + where(first=9.0) + stops() + runs(kept=600000))
        self.assertEqual(letters(p), "N")
        self.assertNotEqual(letters(one(CORES8 + where(first=9.0) + stops() + runs())), "N")

    def test_flushes(self):
        p = one(CORES8 + where(first=15.0) + stops() + runs(flush=700000))
        self.assertEqual(letters(p, p), "B")

    def test_notes(self):
        text = g.report(["cap"], [one(where(cap="20", wait=24.0) + stops())])
        self.assertIn("frame cap on (20%", text)
        self.assertIn("had work but no core", g.report(["x"], [one(where(cpu="83") + stops())]))


class Program(unittest.TestCase):
    def test_from_a_paste(self):
        tool = str(Path(__file__).resolve().parent / "gtwhere.py")
        out = subprocess.run([sys.executable, tool, "-", "--cores", "6"], input=where() + stops(), capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stderr)
        self.assertIn("first= (a first stage could take)          26.0%", out.stdout)
        self.assertIn("A  under 1,000 stops a frame (of the reads counted)     ?    212.0", out.stdout)
        self.assertEqual(subprocess.run([sys.executable, tool], capture_output=True).returncode, 2)


if __name__ == "__main__":
    unittest.main()
