#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""Tests of gtdecide.py, with made-up logs for each outcome of study/s3-design/REPORT.md, round 3. Run: python3 -I test_gtdecide.py"""

import importlib.util
import itertools
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("gtdecide", os.path.join(HERE, "gtdecide.py"))
g = importlib.util.module_from_spec(spec)
spec.loader.exec_module(g)

CARDS = iter(range(10**6))
# The field "Measurements" of the issue form, as the launcher (launch.c, IssueUrl) fills it in for a made-up log: the heaviest 30 seconds of a run.
BLOCK = """gt-where: first=21.9 wait=18.8 cpu=89 | regs=8.1 tests=1.1 find=8.6 start=1.3 cache=38 record=9.4 events=13 fork=1.3 | idle=9.0 card=0.7 upload=2.6 join=4.6 cap=0.0 other=1.8 | draws=1890 disp=322 fps=54 looks=2670
gt-cache: cache=38.0 targets=4.1 textures=9.8 views=1.2 buffers=15.3 bda=2.4 pipeline=3.1 rest=2.1 | buf=9412/8105 vtx=3120 tex=5210/4822 rt=2301/1650 pso=1890/1240
gt-buffers: all=15.3 range=0.4 miss=0.8 make=0.1 slow=3.4 written=2.0 vi=0.6 | map=610 dead=2.0 back=40 both=30 new=178 void=0.0 maps=36 slows=790 vis=75 made=0.3/0.1 gone=0.2 newKiB=1890
memroutes: v=1 sparse=1/1 spq=1 spspace=1048576MiB
launcher: card-memory lines in this run: 0 tight, 0 failed
card-memory: now at 150s, 4916 of 7321 MiB, limit 5909: cached buffers 659 textures 1340 driver 480; PC 1220
latency: n 222, out 0, fg 227, draws 1860, all 49/57/119, pad 4.4/7.4/8.1, game 22/26/85, wait 0.0/0.0/0.0, card 22/26/86, show 0.6/1.0/7.6~
launcher: no room here for gt-stops, windows-sched, fork-runs (see report.txt)
"""


def write(rest=0.5, **v):
    """The three lines of one write (and "gt-stops:" behind them, as in a log)."""
    d = dict(range=0.0, miss=0.0, make=0.0, slow=0.0, written=1.0, vi=0.0, map=0, dead=0, back=0, both=0, new=0, void=0, maps=1, slows=0, vis=0,
             made_a=0.1, made_b=0.0, gone=0.0, kib=64, draws=1850, cpu="89", idle=9.0, card=0.7, cap=0.0, wait=18.8, all=None, buffers=None)
    d.update(v)
    total = sum(d[n] for n in g.SHARES) + rest
    d["all"] = total if d["all"] is None else d["all"]
    d["buffers"] = d["all"] if d["buffers"] is None else d["buffers"]
    n = lambda x: f"{x:.1f}" if x < 9.95 else f"{x:.0f}"
    return (f"gt-where: first=21.9 wait={n(d['wait'])} cpu={d['cpu']} | regs=8.1 tests=1.1 find=8.6 start=1.3 cache=38 record=9.4 events=13 fork=1.3 | idle={n(d['idle'])} "
            f"card={n(d['card'])} upload=2.6 join=4.6 cap={n(d['cap'])} other=1.8 | draws={d['draws']} disp=322 fps=54 looks=2670\n"
            f"gt-cache: cache=38.0 targets=5.0 textures=9.0 views=1.0 buffers={d['buffers']:.1f} bda=1.0 pipeline=2.0 rest=1.0 | buf=9412/8105 vtx=3120 tex=5210/4822 rt=2301/1650 pso=1392/1240\n"
            f"gt-buffers: all={d['all']:.1f} " + " ".join(f"{s}={d[s]:.1f}" for s in g.SHARES) + " | " + " ".join((f"{s}={d[s]:.0f}" if s == "maps" else f"{s}={n(d[s])}") for s in g.COUNTS) +
            f" made={n(d['made_a'])}/{n(d['made_b'])} gone={n(d['gone'])} newKiB={n(d['kib'])}\n"
            "gt-stops: stops=9.1 | regs=3751 stops=0.0 queue=0.0/108 card=0.0/24 | vertex=395 stops=0.0 queue=0.0/6.0 card=0.0/0.0 | shader=12k stops=9.1 queue=9.1/304 card=0.0/0.0 | writes=233 by-address=0.0 looked=0.26\n")


def head(kind="1", card=None):
    cores, threads = {"1": (6, 12), "2": (8, 16), "3": (4, 8)}[kind]
    return (f'portability: vendor=NVIDIA(0x10de) device="Card {next(CARDS) if card is None else card}" driver="NVIDIA 621.40" (0x1) cpu_cores={threads} subgroup=32(min=32,max=32,ctrl=1,wave64=0) rebar=0\n'
            f"core reserve: {cores} physical cores, {cores} fast: gpu=1 spec=1 worker=1\n" + ("" if kind == "3" else "fork-draws: forks=3209 worker-draws=124247 gpu-thread-draws=257305\n") +
            "gt-where: on, a line every 30 seconds (KYTY_GT_WHERE)\n")


def log(kind="1", fights=3, each=4, jitter=0.0, card=None, **v):
    """A log: `fights` fights of `each` lines with a menu in front of each; every second line `jitter` higher, the others lower, in miss and slow."""
    text, i = head(kind, card), 0
    for _ in range(fights):
        text += write(draws=300)
        for _ in range(each):
            w = dict(v)
            for name in ("miss", "slow"):
                w[name] = max(0.0, w.get(name, 0.0) + (jitter if i % 2 else -jitter))
            text += write(**w)
            i += 1
    return text


def pc(text, kind=None, deep=3.0, small=1.0):
    p = g.join([g.read(text)])
    if kind:
        p["kind"] = kind
    return g.answers(p, deep, small)


def all_kinds(**v):
    return [pc(log(k, **v)) for k in "123"]


def acts(pcs, tried=()):
    small, idea, _ = g.decide(pcs, tried)
    return small[1], idea[1], small[0], idea[0]


QUIET = dict(range=0.1, miss=0.2, slow=0.4, map=100, new=100)


class Outcomes(unittest.TestCase):
    """B.5 and B.7, row by row."""

    def test_nothing_anywhere_closes_both(self):
        self.assertEqual(acts(all_kinds(**QUIET)), (g.NOTHING, g.CLOSE, "B.5 last row", "B.7 row 1"))

    def test_critic_round_1_small_miss_large_slow_new_addresses(self):
        self.assertEqual(acts(all_kinds(range=0.3, miss=1.2, slow=6.0, new=1200)), (g.SHORTEN, g.MEASURE, "B.5 Short", "B.7 row 2"))

    def test_the_same_after_changes_of_the_map(self):
        pcs = all_kinds(range=0.3, miss=1.2, slow=6.0, map=1200)
        self.assertEqual(acts(pcs), (g.REPAIR, g.MEASURE, "B.5 Keep", "B.7 row 2"))
        self.assertIn("own range did not change", g.decide(pcs)[0][2])

    def test_critic_round_2_new_places_in_a_full_table(self):
        # The memory map never changes, nothing comes back: full= said "repair the list" here.
        self.assertEqual(acts(all_kinds(range=0.3, miss=1.2, slow=3.0, new=1010, back=12))[0], g.SHORTEN)

    def test_critic_round_2_the_same_places_come_back(self):
        pcs = all_kinds(range=0.3, miss=1.2, slow=3.0, new=150, back=600)
        self.assertEqual(acts(pcs)[0], g.REPAIR)
        self.assertIn("larger table", g.decide(pcs)[0][2])

    def test_critic_of_unit_m2_pushed_out_and_the_map_changed(self):
        """His model (1,000 of 1,700 buffers come back after 30 frames, the map changes every 30), 1,027 misses a frame: 16 % are still in the table, 67 %
        were pushed out before the map changed. Without a class of its own map= read 84 %, and the tool named the repair that saves 11 %."""
        shares = dict(range=0.3, miss=1.2, slow=3.0, maps=60)
        small = g.decide(all_kinds(map=167, both=690, back=10, new=160, **shares))[0]
        self.assertEqual(small[:2], ("B.5 Keep", g.REPAIR))
        self.assertIn("together; one alone does not help", small[2])
        self.assertIn("wins 3.80 points", small[2])  # 4.5 x (167 + 690 + 10) / 1,027
        old = g.decide(all_kinds(map=857, back=10, new=160, **shares))[0]  # What the line without the class made of it.
        self.assertIn("still in the table", old[2])
        self.assertNotIn("together", old[2])

    def test_the_class_names_its_repair(self):
        for best, words, points in (("map", "own range did not change; that wins", "3.00"), ("back", "a larger table; that wins", "3.00"),
                                    ("both", "together", "4.00"), ("dead", "merged or dropped", "3.00")):
            pcs = all_kinds(miss=1.0, slow=4.0, **{**dict(map=100, back=100, both=100, dead=100, new=100), best: 600})
            text = g.decide(pcs)[0][2]
            self.assertIn(words, text, best)
            self.assertIn(f"wins {points} points", text, best)  # Of 5 points, 600 (both: and 100 and 100) of 1,000 misses.
            self.assertAlmostEqual(pcs[0]["numbers"]["keep"][0], 4.5)  # Each class is something that the table lost.

    def test_all_misses_are_both(self):
        self.assertIsNone(pc(log("1", miss=1.0, slow=2.0, both=800))["wrong"])  # Misses are counted: no contradiction.

    def test_short_way_next_when_the_list_was_repaired(self):
        pcs = all_kinds(range=0.3, miss=1.2, slow=3.0, new=150, back=600)
        self.assertEqual(acts(pcs, ("keep",))[0], g.SHORTEN)
        self.assertTrue(any("tried" in n for n in g.decide(pcs, ("keep",))[2]))

    def test_dead_buffers(self):
        self.assertIn("merged or dropped", g.decide(all_kinds(miss=1.0, slow=2.0, dead=500, new=100))[0][2])

    def test_a_repair_at_1_15_and_the_idea_closed(self):
        self.assertEqual(acts(all_kinds(range=0.2, miss=0.6, slow=1.5, map=500, new=500)), (g.REPAIR, g.CLOSE, "B.5 Keep", "B.7 row 1"))

    def test_making_buffers_leads_to_the_trial(self):
        pcs = all_kinds(range=0.1, miss=0.2, make=4.0, slow=0.4, new=100)
        self.assertEqual(acts(pcs), (g.NOTHING, g.TRIAL, "B.5 last row", "B.7 row 3"))
        self.assertTrue(any("larger buffers" in n for n in g.decide(pcs)[2]))

    def test_trial_only_when_no_repair_waits(self):
        pcs = all_kinds(range=1.0, miss=4.0, slow=0.5, new=900)
        self.assertEqual(acts(pcs)[1], g.MEASURE)
        self.assertEqual(acts(pcs, ("keep", "short"))[1::2], (g.TRIAL, "B.7 row 3"))

    def test_trial_needs_two_pcs(self):
        loud = dict(miss=4.0, slow=0.0, new=900)
        both = ("keep", "short")
        self.assertEqual(acts([pc(log("1", **loud)), pc(log("2", **QUIET)), pc(log("3", **QUIET))], both)[1::2], (g.MEASURE, "B.7 row 4"))
        self.assertEqual(acts([pc(log("1", **loud)), pc(log("1", **loud))], both)[1], g.TRIAL)
        same = [pc(log("1", card="RTX 5060", **loud)), pc(log("1", card="RTX 5060", **loud))]
        self.assertEqual(acts(same, both)[1::2], (g.MEASURE, "B.7 row 4"))
        self.assertTrue(any("one PC" in n for n in g.decide(same, both)[2]))

    def test_only_the_high_reading(self):
        self.assertEqual(acts(all_kinds(miss=0.5, slow=6.0, new=900), ("keep", "short"))[1::2], (g.MEASURE, "B.7 row 5"))

    def test_vertex_holds_up_nothing(self):
        pcs = all_kinds(miss=4.0, slow=0.1, vi=2.0, new=900)
        self.assertEqual(acts(pcs, ("keep", "short"))[1], g.TRIAL)
        self.assertTrue(any("Vertex" in n for n in g.decide(pcs)[2]))

    def test_range_alone_is_no_reason(self):
        self.assertEqual(acts(all_kinds(range=2.0, miss=0.2, slow=0.2, new=900)), (g.NOTHING, g.CLOSE, "B.5 last row", "B.7 row 1"))


class Mixed(unittest.TestCase):
    """B.6: missing, unclear and contradictory logs."""

    def test_nothing_closes_without_all_three_kinds(self):
        for kinds in ("1", "2", "3", "12", "13", "23", "111"):
            self.assertEqual(acts([pc(log(k, **QUIET)) for k in kinds])[:2], (g.MEASURE, g.MEASURE), kinds)

    def test_nobody_answers(self):
        self.assertEqual(acts([pc(head())])[:2], (g.MEASURE, g.MEASURE))

    def test_one_player_starts_a_repair(self):
        self.assertEqual(acts([pc(log("1", miss=1.0, slow=2.0, map=900))])[:2], (g.REPAIR, g.MEASURE))

    def test_one_yes_starts_a_repair_against_a_no_of_the_same_kind(self):
        self.assertEqual(acts([pc(log("1", miss=1.0, slow=2.0, map=900)), pc(log("1", **QUIET))])[0], g.REPAIR)

    def test_a_third_pc_decides_only_for_idea_3(self):
        loud, quiet = dict(miss=1.0, slow=4.0, new=900), QUIET
        others = [pc(log("2", **quiet)), pc(log("3", **quiet))]
        both = ("keep", "short")
        self.assertEqual(acts([pc(log("1", **loud)), pc(log("1", **quiet))] + others, both)[1], g.MEASURE)
        self.assertEqual(acts([pc(log("1", **loud)), pc(log("1", **quiet)), pc(log("1", **quiet))] + others, both)[1], g.CLOSE)

    def test_kinds_differ(self):
        # Yes on two PCs of one kind, no on the others: goes on for the kind that said yes.
        loud = dict(miss=4.0, new=900)
        self.assertEqual(acts([pc(log("3", **loud)), pc(log("3", **loud)), pc(log("1", **QUIET)), pc(log("2", **QUIET))], ("keep", "short"))[1], g.TRIAL)

    def test_unclear_never_closes(self):
        for each in (1.6, 1.4):  # The mean above the price, and below it.
            wide = [pc(log(k, miss=each, slow=each, jitter=1.3, new=900)) for k in "123"]
            self.assertEqual({p["answer"]["high"] for p in wide}, {g.UNCLEAR})
            self.assertEqual(acts(wide, ("keep", "short"))[1::2], (g.MEASURE, "B.7 row 6"))

    def test_buffers_made_elsewhere_stop_the_close(self):
        pcs = all_kinds(made_b=0.4, gone=0.4, **QUIET)
        self.assertEqual(pcs[0]["answer"]["high"], g.UNCLEAR)
        self.assertEqual(acts(pcs)[1], g.MEASURE)
        self.assertEqual(acts(all_kinds(made_b=0.2, gone=0.2, **QUIET))[1], g.CLOSE)

    def test_unknown_kind_never_closes_but_may_repair(self):
        self.assertEqual(acts([pc(log("1", **QUIET), kind="?")] * 3)[1], g.MEASURE)
        self.assertEqual(acts([pc(log("1", miss=1.0, slow=2.0, map=900), kind="?")])[0], g.REPAIR)

    def test_every_combination(self):
        """All answers of three PCs to all five names: there is always one action, and no careless one."""
        four = (g.YES, g.NO, g.UNCLEAR, g.NONE)
        blank = dict(lines=[dict(map=1.0, back=0.0, both=0.0, dead=0.0, new=0.0, pot=1.0, make=0.0, low=1.0)], machine=None)
        for high in itertools.product(four, repeat=3):
            for low in itertools.product(four, repeat=3):
                for keep, short, vertex in itertools.product(four, repeat=3):
                    for tried in ((), ("keep",), ("keep", "short")):
                        pcs = [dict(blank, kind=k, answer=dict(high=h, low=l, keep=keep, short=short, vertex=vertex)) for k, h, l in zip("123", high, low)]
                        small, idea, _, rule = acts(pcs, tried)
                        self.assertIn(small, g.SENTENCE)
                        self.assertIn(idea, (g.CLOSE, g.TRIAL, g.MEASURE))
                        self.assertEqual(idea == g.CLOSE, high == (g.NO,) * 3)
                        if idea == g.TRIAL:
                            self.assertGreaterEqual(low.count(g.YES), 2)
                            self.assertNotIn(small, (g.REPAIR, g.SHORTEN))
                        if small == g.NOTHING:
                            self.assertEqual(vertex, g.NO)


class Lines(unittest.TestCase):
    """B.3 and B.4: which lines count, and the numbers."""

    def refused(self, **v):
        p = g.read(head() + write(**v))
        return p["refused"], len(p["lines"]), p["wrong"]

    def test_refused_lines(self):
        self.assertEqual(self.refused(), ({}, 1, None))
        self.assertEqual(self.refused(draws=1416), ({"few draws": 1}, 0, None))  # The study's one line.
        self.assertEqual(self.refused(draws=1500)[1], 1)
        self.assertEqual(self.refused(cpu="60"), ({"no core": 1}, 0, None))
        self.assertEqual(self.refused(cpu="?")[1], 1)
        self.assertEqual(self.refused(idle=19.6, wait=28.0, cpu="70"), ({"not the limit": 1}, 0, None))
        self.assertEqual(self.refused(cap=15.0, wait=28.0, cpu="70")[0], {"not the limit": 1})

    def test_contradictions_refuse_the_log(self):
        for v in (dict(all=9.0, buffers=8.7), dict(miss=2.0, slow=3.0, new=9, all=4.0), dict(miss=0.8)):
            self.assertIsNotNone(self.refused(**v)[2], v)
        self.assertIsNone(self.refused(all=9.0, buffers=9.1)[2])
        p = pc(log("1", miss=1.0, slow=2.0, map=900) + write(miss=3.0))
        self.assertEqual(set(p["answer"].values()), {g.NONE})
        self.assertIn("contradict", p["why"])

    def test_lines_that_are_not_whole(self):
        whole = write(miss=1.0, new=5)
        rows = whole.splitlines(True)
        for text in (rows[0], rows[0] + rows[2], rows[0] + rows[1], rows[0] + rows[1] + rows[2][:60] + "\n", rows[0][:80] + "\n" + rows[1] + rows[2],
                     rows[0] + rows[1] + rows[2].replace("back=", "full=")):
            p = g.read(text + whole)
            self.assertEqual((len(p["lines"]), p["refused"]), (1, {"not whole": 1}), text)

    def test_ten_lines_from_three_fights(self):
        self.assertIn("10 are needed", pc(log("1", fights=3, each=3, **QUIET))["why"])
        self.assertIn("3 are needed", pc(log("1", fights=2, each=6, **QUIET))["why"])
        self.assertIsNone(pc(log("1", fights=3, each=4, **QUIET))["why"])

    def test_the_names(self):
        n = g.names_of(dict(range=0.4, miss=0.8, make=0.1, slow=3.4, written=2.0, vi=0.6, map=610.0, dead=2.0, back=40.0, both=0.0, new=178.0, void=0.0, made_b=0.1, gone=0.2))
        for name, want in dict(pot=4.6, keep=4.6 * 652 / 830, short=4.2, vertex=0.6, low=0.9, high=4.9, elsewhere=0.3).items():
            self.assertAlmostEqual(n[name], want, msg=name)
        n = g.names_of(dict(range=1.0, miss=0.0, make=0.0, slow=0.0, vi=0.0, map=0.0, dead=0.0, back=0.0, both=0.0, new=50.0, void=150.0, made_b=0.0, gone=0.0))
        self.assertAlmostEqual(n["pot"], 0.25)
        n = g.names_of(dict(range=0.0, miss=0.1, make=0.0, slow=0.2, vi=0.0, map=0.0, dead=0.0, back=0.0, both=0.0, new=0.0, void=0.0, made_b=0.0, gone=0.0))
        self.assertEqual(n["keep"], 0.0)

    def test_the_spread(self):
        mean, low, high = g.spread([1.0, 3.0] * 5)
        self.assertAlmostEqual(mean, 2.0)
        self.assertAlmostEqual(high - mean, 2.26 * (10 / 9) ** 0.5 / 10**0.5, places=6)
        self.assertAlmostEqual(mean - low, high - mean)
        self.assertEqual((g.t95(10), g.t95(20), g.t95(500)), (2.26, 2.09, 2.04))

    def test_the_engines_own_line(self):
        # Printed by check/proto/linetest.cpp, from the patch's BufferLine and the unit's CacheLine.
        rows = write().splitlines(True)
        text = rows[0] + ("gt-cache: cache=15.3 targets=0.0 textures=0.0 views=0.0 buffers=15.3 bda=0.0 pipeline=0.0 rest=0.0 | buf=0/0 vtx=0 tex=0/0 rt=0/0 pso=0/0\n"
                          "gt-buffers: all=15.3 range=0.4 miss=0.8 make=0.1 slow=3.4 written=2.0 vi=0.6 | map=610 dead=2.0 back=40 both=30 new=178 void=0.0 maps=36 slows=790 vis=75 made=0.3/0.1 gone=0.2 newKiB=120\n")
        p = g.read(text.replace("\n", "\r\n"))
        self.assertEqual((len(p["lines"]), p["wrong"]), (1, None))
        self.assertAlmostEqual(p["lines"][0]["pot"], 4.6)

    def test_kinds(self):
        self.assertEqual([g.read(log(k))["kind"] for k in "123"], ["1", "2", "3"])
        self.assertEqual(g.read(write())["kind"], "?")


class Pasted(unittest.TestCase):
    """The field "Measurements" of a report, pasted into a file: one line that counts."""

    def test_a_block(self):
        for text in (BLOCK, BLOCK.replace("\n", "\r\n"), "### Measurements\n\n```text\n" + BLOCK + "```\n\n### Report zip\n", BLOCK.rstrip("\n")):
            p = g.read(text)
            self.assertEqual((len(p["lines"]), p["refused"], p["wrong"], p["kind"]), (1, {}, None, "?"))
            self.assertEqual((p["lines"][0]["draws"], p["lines"][0]["newKiB"]), (1890.0, 1890.0))
            self.assertAlmostEqual(p["lines"][0]["pot"], 4.6)

    def test_a_block_that_does_not_count(self):
        p = g.read("launcher: no 30 seconds of this run count as evidence (1 no core), these are the heaviest\n" + BLOCK.replace("cpu=89", "cpu=50"))
        self.assertEqual((p["lines"], p["refused"]), ([], {"no core": 1}))

    def test_a_block_that_lost_lines(self):
        rows = BLOCK.splitlines(True)  # After a crash there is less room in the link.
        p = g.read("".join(rows[:2]) + "launcher: no room here for gt-buffers, memroutes, latency, gt-stops, gt-draw, windows-sched, fork-runs (see report.txt)\n")
        self.assertEqual((p["lines"], p["refused"]), ([], {"not whole": 1}))

    def test_after_a_crash(self):
        p = g.read("launcher: the measurements are in report.txt\n")
        self.assertEqual((p["lines"], p["refused"]), ([], {}))

    def test_blocks_of_one_pc(self):
        ten = g.answers(g.join([g.read(BLOCK) for _ in range(10)]), 3.0, 1.0)
        self.assertEqual((len(ten["lines"]), ten["stretches"], ten["why"]), (10, 10, None))
        self.assertEqual(ten["answer"]["keep"], g.YES)


class Repairs(unittest.TestCase):
    """B.5: whether a repair stays."""

    def test_compare(self):
        before = pc(log("1", range=0.2, miss=0.6, slow=1.5, map=500, new=500, jitter=0.2, card="x"))
        half, same = pc(log("1", range=0.1, miss=0.4, slow=0.9, map=20, new=500, jitter=0.2, card="x")), pc(log("1", range=0.2, miss=0.6, slow=1.4, map=20, new=900, jitter=0.2, card="x"))
        self.assertIs(g.compare(before, half)[0], True)   # 0.9 of 2.3 points: less than the 1 of the start, and it stays.
        self.assertIs(g.compare(before, same)[0], False)  # No sure drop.
        self.assertIs(g.compare(half, before)[0], False)  # Worse.
        self.assertIsNone(g.compare(before, pc(head()))[0])


class Program(unittest.TestCase):
    def run_tool(self, *args):
        r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "gtdecide.py"), *args], capture_output=True, text=True, timeout=60)
        return r.returncode, r.stdout, r.stderr

    def test_as_called(self):
        with tempfile.TemporaryDirectory() as d:
            def put(name, text, encoding="utf-8"):
                path = os.path.join(d, name)
                with open(path, "w", encoding=encoding) as f:
                    f.write(text)
                return path
            quiet = [put(f"q{k}.log", log(k, **QUIET)) for k in "123"]
            code, out, _ = self.run_tool(*quiet)
            self.assertEqual(code, 0)
            self.assertIn("round 3", out.splitlines()[0])
            together = out[out.index("=== all together"):]
            self.assertIn(g.SENTENCE[g.CLOSE], together)
            self.assertIn(g.SENTENCE[g.NOTHING], together)
            self.assertEqual(out.count("this log alone"), 3)
            self.assertNotIn(g.SENTENCE[g.CLOSE], out[:out.index("=== all together")])  # One log alone closes nothing.
            # Another kind by hand; other prices; two logs of one PC; a log of PowerShell.
            self.assertIn(g.SENTENCE[g.MEASURE], self.run_tool("--kinds", "1,1,3", *quiet)[1].split("=== all together")[1])
            self.assertIn(g.SENTENCE[g.SHORTEN], self.run_tool("--small", "0.5", *quiet)[1])
            parts = [put(f"p{i}.log", log("1", fights=2, each=3, card="same", miss=1.0, slow=2.0, map=900)) for i in range(2)]
            self.assertNotIn(g.SENTENCE[g.REPAIR], self.run_tool(parts[0])[1])
            self.assertIn(g.SENTENCE[g.REPAIR], self.run_tool("+".join(parts))[1])
            self.assertIn("lines that count: 12", self.run_tool(put("w.log", log("1", **QUIET), "utf-16"))[1])
            self.assertIn("the repair stays", self.run_tool("--compare", put("b.log", log("1", miss=1.0, slow=2.0, map=900)), quiet[0])[1])
            for wrong in ((), ("--kinds", "1", *quiet), ("--kinds", "4", quiet[0]), ("--tried", "x", quiet[0]), ("--what", quiet[0]), ("--compare", quiet[0]), (os.path.join(d, "none.log"),)):
                self.assertEqual(self.run_tool(*wrong)[0], 2, wrong)


if __name__ == "__main__":
    unittest.main()
