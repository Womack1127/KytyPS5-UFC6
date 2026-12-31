#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""gtdecide.py - reads the measuring lines of test version 7 ("gt-where:", "gt-cache:", "gt-buffers:") out of players' logs and
applies the decision rules of study part 3, study/s3-design/REPORT.md, ROUND 3 of 30 December 2026, sections B.2 to B.7,
with one class more (both=: pushed out of our table AND the memory map changed).

  python3 -I gtdecide.py <log> [<log> ...]
  python3 -I gtdecide.py --compare <log before a repair> <log after it, same PC>

Each argument is one PC (B.6). Several logs of one PC and one setting: joined with a plus, first.log+second.log.
  --kinds 1,3     the kinds of PC (B.6), in the arguments' order, where the log does not say it or says it wrong; ? = not known
                  1: older or slower, six cores, draw workers on   2: fast, draw workers on   3: draw workers off
                  (By itself the tool goes by the number of cores: up to six is 1, more is 2. A fast six-core PC needs --kinds.)
  --tried keep,short   repairs that were built already (B.5), whether they helped or not
  --deep 3 --small 1   the two prices, in points (B.2)
Logs are data: nothing in them is run. Exit code: 0 = rules applied, 2 = wrong call or a file that cannot be read.
"""

import math
import re
import sys

RULES = "study/s3-design/REPORT.md, round 3 (30 December 2026), B.2 to B.7"
DRAWS, CPU, WAITS, LINES, STRETCHES, ELSEWHERE = 1500.0, 0.85, 20.0, 10, 3, 0.5  # B.4; the last one: B.3, buffers made or dropped elsewhere, a frame.
NUM = r"([0-9]+(?:\.[0-9]+)?)"
WHERE = re.compile(r"gt-where: first=\S+ wait=%s cpu=(\S+) \| .+ \| idle=%s card=%s upload=\S+ join=\S+ cap=%s other=\S+ \| draws=%s disp=\S+ fps=%s looks=\d+\s*$" % ((NUM,) * 6))
CACHE = re.compile(r"gt-cache: cache=\S+ targets=\S+ textures=\S+ views=\S+ buffers=%s bda=\S+ pipeline=\S+ rest=\S+ \| buf=\S+ vtx=\S+ tex=\S+ rt=\S+ pso=\S+\s*$" % NUM)
SHARES, COUNTS = ("range", "miss", "make", "slow", "written", "vi"), ("map", "dead", "back", "both", "new", "void", "maps", "slows", "vis")
BUFFERS = re.compile("gt-buffers: all=" + NUM + "".join(" %s=%s" % (n, NUM) for n in SHARES) + r" \|" + "".join(" %s=%s" % (n, NUM) for n in COUNTS) +
                     r" made=%s/%s gone=%s newKiB=%s\s*$" % ((NUM,) * 4))
# Two-sided 95 % of Student's t, for n - 1 = 1, 2, 3 ...
T = (12.71, 4.30, 3.18, 2.78, 2.57, 2.45, 2.36, 2.31, 2.26, 2.23, 2.20, 2.18, 2.16, 2.14, 2.13, 2.12, 2.11, 2.10, 2.09, 2.09, 2.08, 2.07, 2.07, 2.06, 2.06, 2.06,
     2.05, 2.05, 2.05, 2.04)
YES, NO, UNCLEAR, NONE = "yes", "no", "unclear", "cannot answer"
REPAIR, SHORTEN, TRIAL, CLOSE, MEASURE, NOTHING = "repair the list", "shorten the slow way", "lab trial", "close the idea", "keep measuring", "no small repair is needed"
SENTENCE = {
    REPAIR: "Repair the list: our own table loses entries that are needed again.",
    SHORTEN: "Shorten the slow way: make binding a buffer behind a failed search cheaper, in our own code.",
    TRIAL: "Lab trial: measure binding on real cards with the separate program. Still no build.",
    CLOSE: "Close the idea: even its best case is under the price on all three kinds of PC.",
    MEASURE: "Keep measuring: build nothing, close nothing.",
    NOTHING: "No small repair is needed: each is under its price on all three kinds of PC.",
}
KINDS = {"1": "older six-core PC, workers on", "2": "fast PC, workers on", "3": "draw workers off", "?": "kind not known"}
NAMES = (("keep", "Keep"), ("short", "Short"), ("vertex", "Vertex"), ("low", "Idea 3, low"), ("high", "Idea 3, high"))


def t95(n):
    return T[min(n - 1, len(T)) - 1]


def spread(values):
    """(mean, low end, high end) of a PC's own lines (B.4)."""
    n, mean = len(values), sum(values) / len(values)
    half = t95(n) * math.sqrt(sum((v - mean) ** 2 for v in values) / (n - 1) / n) if n > 1 else math.inf
    return mean, mean - half, mean + half


def names_of(line):
    """The names of B.3, for one line."""
    lost = line["map"] + line["dead"] + line["back"] + line["both"]
    misses = lost + line["new"]
    ranged = line["range"] * misses / (misses + line["void"]) if misses + line["void"] > 0 else line["range"]
    pot = ranged + line["miss"] + line["slow"]
    return {"pot": pot, "keep": pot * lost / misses if misses > 0 else 0.0, "short": line["miss"] + line["slow"], "vertex": line["vi"],
            "low": line["miss"] + line["make"], "high": line["miss"] + line["make"] + line["slow"] + line["vi"],
            "elsewhere": line["made_b"] + line["gone"]}


def refusal(line):
    """Why a whole line does not count (B.4), or None."""
    if line["draws"] < DRAWS:
        return "few draws"
    if line["cpu"] is not None and line["cpu"] < CPU * (100.0 - line["wait"]):
        return "no core"
    if line["idle"] + line["card"] + line["cap"] >= WAITS:
        return "not the limit"
    return None


def contradiction(line):
    """What in the line cannot be (B.4), or None. (Six rounded numbers may be 0.35 above their rounded sum.)"""
    if abs(line["all"] - line["buffers"]) > 0.1001:
        return "all= is not buffers="
    if sum(line[n] for n in SHARES) > line["all"] + 0.3501:
        return "the parts are more than all="
    if line["map"] + line["dead"] + line["back"] + line["both"] + line["new"] == 0 and line["miss"] > 0.5:
        return "time for misses, but no miss counted"
    return None


def read(text):
    """One log: {"lines": [...], "refused": {reason: n}, "stretches": n, "wrong": what or None, "kind", "machine"}."""
    log = {"lines": [], "refused": {}, "stretches": 0, "wrong": None}
    where = cache = None  # The lines of one write, one behind the other.
    in_stretch, whole = False, False

    def refuse(why):
        log["refused"][why] = log["refused"].get(why, 0) + 1

    def close():
        nonlocal where, cache
        if where is not None and not whole:
            refuse("not whole")
        where = cache = None
    for row in text.splitlines():
        if "gt-where: first=" in row:
            close()
            whole = False
            m = WHERE.search(row)
            if m is None:
                refuse("not whole")
            else:
                where = dict(zip(("wait", "cpu", "idle", "card", "cap", "draws", "fps"), m.groups()))
        elif "gt-fork: s=" in row and where is not None and cache is None:
            where = None  # A report's further windows: only gt-where, gt-fork and gt-fork2 of each (forkwhat.py). Not a line that is damaged.
            whole = True
        elif "gt-cache:" in row and where is not None:
            cache = CACHE.search(row)
        elif "gt-buffers:" in row and where is not None:
            m = BUFFERS.search(row)
            try:
                cpu = None if where["cpu"] == "?" else float(where["cpu"])
            except ValueError:
                m = None
            if m is None or cache is None:
                close()
                continue
            line = {k: float(v) for k, v in where.items() if k != "cpu"}
            line.update(cpu=cpu, buffers=float(cache[1]), **dict(zip(("all",) + SHARES + COUNTS + ("made_a", "made_b", "gone", "newKiB"), map(float, m.groups()))))
            whole = True
            log["wrong"] = log["wrong"] or contradiction(line)
            why = refusal(line)
            if why is None:
                log["stretches"] += 0 if in_stretch else 1
                in_stretch = True
                log["lines"].append({**line, **names_of(line)})
            else:
                refuse(why)
                in_stretch = in_stretch and why != "few draws"  # Only a menu or a loading screen stands between two fights.
            where = cache = None
    close()
    cores = re.search(r"core reserve: (\d+) physical cores", text)
    device = re.search(r'portability: .*device="([^"]*)".* cpu_cores=(\d+)', text)
    workers = "fork-draws: forks=" in text or "fork-draws: workers=" in text
    log["kind"] = "?" if cores is None else "3" if not workers else "1" if int(cores[1]) <= 6 else "2"
    log["machine"] = (device[1], device[2], cores[1]) if device and cores else None
    return log


def join(logs):
    """Several logs of one PC."""
    out = {"lines": [x for l in logs for x in l["lines"]], "refused": {}, "stretches": sum(l["stretches"] for l in logs),
           "wrong": next((l["wrong"] for l in logs if l["wrong"]), None), "kind": logs[0]["kind"], "machine": logs[0]["machine"]}
    if any(l["kind"] != out["kind"] for l in logs):
        out["kind"] = "?"
    for l in logs:
        for why, n in l["refused"].items():
            out["refused"][why] = out["refused"].get(why, 0) + n
    return out


def answers(pc, deep, small):
    """What one PC says to each name (B.4)."""
    pc["why"] = ("the marks contradict each other: " + pc["wrong"] if pc["wrong"] else
                 f"{len(pc['lines'])} lines count, {LINES} are needed" if len(pc["lines"]) < LINES else
                 f"the lines come from {pc['stretches']} fight(s), {STRETCHES} are needed, with a minute of menu between them" if pc["stretches"] < STRETCHES else None)
    pc["numbers"], pc["answer"] = {}, {}
    for name in ("pot", "elsewhere") + tuple(n for n, _ in NAMES):
        values = [l[name] for l in pc["lines"]]
        pc["numbers"][name] = spread(values) if len(values) > 1 else None
    for name, _ in NAMES:
        bar = deep if name in ("low", "high") else small
        if pc["why"]:
            pc["answer"][name] = NONE
            continue
        _, low, high = pc["numbers"][name]
        pc["answer"][name] = YES if low >= bar else NO if high < bar else UNCLEAR
        if name == "high" and pc["answer"][name] == NO and pc["numbers"]["elsewhere"][2] > ELSEWHERE:
            pc["answer"][name] = UNCLEAR
            pc["note"] = "Idea 3, high: no \"no\", because too many buffers are made or dropped where the marks do not see it"
    return pc


def vote(pcs, kind, name):
    """What a kind of PC says, for closing and for idea 3 (B.6): the answer that more PCs give than all others together."""
    said = [p["answer"][name] for p in pcs if p["kind"] == kind and p["answer"][name] != NONE]
    for answer in (YES, NO):
        if said.count(answer) * 2 > len(said):
            return answer
    return UNCLEAR if said else NONE


def lost_class(pcs):
    """The largest class of lost entries, and what repairs it. `both` needs two repairs together: neither alone keeps such an entry."""
    lines = [l for p in pcs for l in p["lines"]]
    found = {n: sum(l[n] for l in lines) for n in ("map", "back", "both", "dead")}
    best = max(found, key=found.get)
    text = {"map": "its largest class is still in the table, but the memory map changed: keep entries whose own range did not change",
            "back": "its largest class was pushed out by others: a larger table",
            "both": "its largest class was pushed out and the memory map changed as well: keep entries whose own range did not change AND a larger table, together; one alone does not help",
            "dead": "its largest class are buffers that were merged or dropped: look at who does that"}[best]
    # What the whole class can win at most, with the classes that the same repair keeps as well.
    helped = ("map", "back", "both") if best == "both" else (best,)
    misses = lambda l: l["map"] + l["dead"] + l["back"] + l["both"] + l["new"]
    points = sum(l["pot"] * sum(l[n] for n in helped) / misses(l) for l in lines if misses(l)) / len(lines)
    return best, text + f"; that wins {points:.2f} points at most"


def decide(pcs, tried=()):
    """[(rule, action, reason)] for the small repairs (B.5) and for idea 3 (B.7), and notes."""
    says = lambda name, answer: [p for p in pcs if p["answer"][name] == answer]
    closed = lambda name: all(vote(pcs, kind, name) == NO for kind in "123")
    notes = []
    waiting = None
    if "keep" not in tried and says("keep", YES):
        small = waiting = ("B.5 Keep", REPAIR, lost_class(says("keep", YES))[1])
    elif "short" not in tried and says("short", YES):
        small = waiting = ("B.5 Short", SHORTEN, "first split it with KYTY_DEBUG_OBTAIN_STATS=1, then build the short way")
    elif all(closed(name) for name in ("keep", "short", "vertex") if name not in tried):
        small = ("B.5 last row", NOTHING, "\"no\" on all three kinds of PC")
    else:
        small = ("B.5 not now", MEASURE, "no PC says yes, and not all three kinds say no")
    if says("vertex", YES):
        notes.append("B.5 Vertex: count why the table of vertex and index buffers misses. This holds up nothing else.")
    for name, label in (("keep", "Keep"), ("short", "Short")):
        if name in tried and says(name, YES):
            notes.append(f"{label} is still a yes. Its repair was tried: it does not hold up idea 3 any more.")
    if closed("high"):
        return small, ("B.7 row 1", CLOSE, "high reading: \"no\" on all three kinds"), notes
    if waiting:
        return small, ("B.7 row 2", MEASURE, "a small repair comes first, then read again"), notes
    good = [p for p in says("low", YES) if vote(pcs, p["kind"], "low") == YES]
    machines, distinct = set(), []
    for p in good:
        if p["machine"] is None or p["machine"] not in machines:
            distinct.append(p)
            machines.add(p["machine"])
    if len(distinct) < len(good):
        notes.append("Two logs show the same card and processor. They count as one PC for the trial.")
    if len(distinct) >= 2:
        make = sum(l["make"] for p in distinct for l in p["lines"])
        if make * 2 > sum(l["low"] for p in distinct for l in p["lines"]):
            notes.append("Most of it is making buffers. Before the trial: try larger buffers in our own code (B.8).")
        return small, ("B.7 row 3", TRIAL, f"low reading: yes on {len(distinct)} PCs, and no small repair is waiting"), notes
    if len(distinct) == 1:
        return small, ("B.7 row 4", MEASURE, f"low reading: yes on one PC only; ask one more PC of kind {distinct[0]['kind']} ({KINDS[distinct[0]['kind']]})"), notes
    if says("high", YES):
        return small, ("B.7 row 5", MEASURE, "only the high reading is a yes; find out what is left: the slow way or vertex data"), notes
    return small, ("B.7 row 6", MEASURE, "unclear, mixed or missing"), notes


def show(name, pc):
    out = [f"=== {name}: kind {pc['kind']} ({KINDS[pc['kind']]})", f"  lines that count: {len(pc['lines'])}, from {pc['stretches']} fight(s)"
           + ("; refused: " + ", ".join(f"{n} {why}" for why, n in sorted(pc["refused"].items())) if pc["refused"] else "")]
    if pc["lines"]:
        mean = lambda key: sum(l[key] for l in pc["lines"]) / len(pc["lines"])
        out.append("  a frame: " + " ".join(f"{k}={mean(k):.0f}" for k in ("map", "dead", "back", "both", "new", "void", "slows", "vis")) +
                   f" made={mean('made_a'):.1f}/{mean('made_b'):.1f} gone={mean('gone'):.1f}; fps={mean('fps'):.0f}; changes of the memory map in 30 seconds: {mean('maps'):.0f}")
    for key, label in (("pot", "Pot"),) + NAMES + (("elsewhere", "made or dropped elsewhere"),):
        n = pc["numbers"][key]
        if n is not None:
            out.append(f"  {label:<26}{n[0]:6.2f}   ({n[1]:.2f} to {n[2]:.2f})   {pc['answer'].get(key, '')}")
    if pc["why"]:
        out.append("  cannot answer: " + pc["why"])
    if pc.get("note"):
        out.append("  note: " + pc["note"])
    if pc["lines"] and sum(l["slows"] for l in pc["lines"]) > 1.5 * sum(l["map"] + l["dead"] + l["back"] + l["both"] + l["new"] for l in pc["lines"]):
        out.append("  note: many more slow binds than misses. Look at the marks before a repair is built.")
    return out


def verdict(title, decided):
    small, idea, notes = decided
    return [title, f"  small repairs: [{small[0]}] {SENTENCE[small[1]]} ({small[2]})", f"  idea 3:        [{idea[0]}] {SENTENCE[idea[1]]} ({idea[2]})"] + ["  note: " + n for n in notes]


def compare(before, after):
    """B.5: whether a repair stays. The drop of the Pot, on one PC."""
    for text, pc in (("before", before), ("after", after)):
        if pc["why"]:
            return None, f"cannot say: the log {text} the repair does not count ({pc['why']})"
    a, b = ([l["pot"] for l in pc["lines"]] for pc in (before, after))
    var = lambda v: sum((x - sum(v) / len(v)) ** 2 for x in v) / (len(v) - 1) / len(v)
    drop, half = sum(a) / len(a) - sum(b) / len(b), t95(min(len(a), len(b))) * math.sqrt(var(a) + var(b))
    keep = drop - half > 0
    return keep, (f"the Pot fell by {drop:.2f} points ({drop - half:.2f} to {drop + half:.2f}): " +
                  ("the repair stays, if the pictures are right" if keep else "not a sure drop, the repair stays off and counts as tried"))


def load(argument):
    logs = []
    paths = [argument]
    try:
        open(argument, "rb").close()
    except OSError:
        paths = argument.split("+")
    for path in paths:
        with open(path, "rb") as f:
            data = f.read()
        logs.append(read(data.decode("utf-16" if data[:2] in (b"\xff\xfe", b"\xfe\xff") else "utf-8", errors="replace")))
    return join(logs)


def main(argv):
    options, files = {"--kinds": "", "--tried": "", "--deep": "3", "--small": "1"}, []
    comparing = False
    args = iter(argv)
    try:
        for a in args:
            if a in options:
                options[a] = next(args)
            elif a == "--compare":
                comparing = True
            elif a.startswith("--"):
                raise ValueError(a)
            else:
                files.append(a)
        deep, small = float(options["--deep"]), float(options["--small"])
        kinds = options["--kinds"].split(",") if options["--kinds"] else []
        tried = [t for t in options["--tried"].split(",") if t]
        if not files or (comparing and len(files) != 2) or any(k not in KINDS for k in kinds) or (kinds and len(kinds) != len(files)) or any(t not in ("keep", "short") for t in tried):
            raise ValueError("arguments")
    except (ValueError, StopIteration):
        print(__doc__, file=sys.stderr)
        return 2
    try:
        pcs = [load(f) for f in files]
    except OSError as error:
        print(f"cannot read: {error}", file=sys.stderr)
        return 2
    for pc, kind in zip(pcs, kinds):
        pc["kind"] = kind
    print(f"gtdecide: rules of {RULES}")
    print(f"prices: {deep:g} points for idea 3, {small:g} for a small repair" + (f"; tried already: {', '.join(tried)}" if tried else ""))
    for name, pc in zip(files, pcs):
        answers(pc, deep, small)
        print("\n".join(show(name, pc)))
        if not comparing:
            print("\n".join(verdict("  -- this log alone:", decide([pc], tried))))
    if comparing:
        print("B.5: " + compare(*pcs)[1])
    else:
        print("\n".join(verdict(f"=== all together, {len(pcs)} PC(s):", decide(pcs, tried))))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
