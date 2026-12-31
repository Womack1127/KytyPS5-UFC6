#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""forkwhat.py - which draws could each change to the draw workers reach? Reads the "gt-fork:" and "gt-fork2:" lines (test version 7 and later) and the
"fork-runs:" and "fork-draws:" lines (test version 6, too) out of logs or pasted reports.

  python3 forkwhat.py <log or report> [<another PC's> ...] [--fight N]

Each file is one PC; it can hold several reports, and each report up to three windows of its game (the launcher sends the heaviest three). "-": standard input. Only 30 seconds with at least N draws a frame count (default 1500, as in the
launcher's report). Lines are data: nothing in them is run, and a line that is not whole, or whose numbers contradict each other, is left out and counted.

The numbers are draws for each frame and percent of all draws, and none of them is a gain. Two kinds:
  1    WHAT IF a rule were in force: the draws that this rule would hand over, before any loss (hand-overs that are thrown away or cut short). It is what that
       rule gives, no limit: another rule can give more.
  2-6  draws in reach: those that the thing stands in the way of today. Workers would get a part of them, or lose them again for the next reason.
The same draw can be in several, so do not add them up. 30 seconds in which the workers were switched off (off=1: one did not come back) are left out and
counted. "us" is what these draws cost the main graphics thread today, by the price of a draw in the same
runs (cost-ns); a draw behind a clear or an upload costs more than that. What a field counts: forkGains.h.

A log without the two lines gets "?" for what only they can tell. The few things that the older lines can tell are marked "older lines".
"""

import re
import sys

NUMBER = r"[0-9]+(?:\.[0-9]+)?"
PAIR = re.compile(r"([A-Za-z][A-Za-z-]*)=(%s|\?)(?:/(%s|\?))?$" % (NUMBER, NUMBER))
RUNS = re.compile(r"fork-runs: s=([0-9.]+) frames=(\d+) draws=(\d+) gpu-thread=(\d+) workers-kept=(\d+) thrown-away=(\d+) \|.*could-fork=(\d+) .*"
                  r"ended-by\(runs/draws-in-short-runs\):([^|]*)\|")
DRAWS = re.compile(r"fork-draws: forks=(\d+) worker-draws=(\d+) .*dropped-forks=(\d+) dropped-draws=(\d+) .*\| stops:([^|]*)\| not forked")
FIRST = ("s", "frames", "draws", "workers", "off", "given", "now", "third", "quarter", "fifth", "short", "label", "flush", "compute", "other-draws", "wait", "write", "buffer", "state",
         "rest", "sync", "sync-compute", "all")
LENGTHS = ("runs-short", "late-short", "runs-middle", "late-middle", "runs-long", "late-long")
SECOND = ("handed", "kept", "dropped", *LENGTHS, "again", "again-times", "again-held", "redone", "no-first", "no-second", "no-both", "ready", "stopped", "never-began", "began", "began-second", "first", "first-second", "cost-ns", "join-ms", "guard-ms", "last",
          "work-ms", "replay-ms", "ahead-ms",
          "replayed", "copyKiB", "both-prepared")
# Reasons of a hand-over that was thrown away which are no doing of Thread_Gpu's own draws. (command: another thread wanted something done.)
NOT_TOUCHED = ("not-started", "waits", "early", "unguarded", "command")


def fields(line, start, names):
    """The line's fields as {name: (a, b)}, or None: not whole, or something else in it."""
    text = line[line.index(start) + len(start):].strip()
    out = {}
    for word in text.split():
        if word == "|":
            continue
        m = PAIR.match(word)
        if not m or m[1] in out:
            return None
        out[m[1]] = tuple(None if x in (None, "?") else float(x) for x in (m[2], m[3]))
    order = [n for n in out if not n.startswith(("drop-", "stop-"))]
    return out if order == list(names) and list(out)[-1] == names[-1] else None


def contradiction(f):
    """Numbers that cannot be true together. (Counters are read while they are written: one hand-over can be cut in two at each end.)"""
    slack = 2 * 512
    a = lambda n: f[n][0] or 0.0
    b = lambda n: f[n][1] or 0.0
    if abs(b("handed") - a("given")) > slack or abs(b("handed") - b("kept") - b("dropped") - b("stopped")) > slack:
        return True
    for whole, part in (("dropped", "drop-"), ("stopped", "stop-")):
        for i in (0, 1):
            if (f[whole][i] or 0.0) != sum(v[i] or 0.0 for n, v in f.items() if n.startswith(part)):
                return True
    # (These are booked at the end of the run: one that is open at an edge has up to a hand-over for each 256 draws.)
    if abs(sum(a(n) for n in LENGTHS[::2]) - a("handed")) > 40 or abs(sum(b(n) for n in LENGTHS[::2]) - a("dropped")) > 40 or b("redone") > a("redone"):
        return True
    return a("frames") <= 0 or any(b(n) > a("draws") for n in ("kept", "label", "sync", "all")) or a("now") > a("draws") or a("sync") > a("all") or a("sync-compute") > a("all")


def read(text):
    """One PC: {"fork": [whole pairs of lines], "runs": [...], "drops": [...], "broken": n}. fork_broken: those of the two new lines alone."""
    pc = {"fork": [], "runs": [], "drops": [], "broken": 0, "fork_broken": 0}
    first = None
    for line in text.splitlines():
        if "gt-fork: s=" in line:
            pc["fork_broken"] += first is not None
            first = fields(line, "gt-fork: ", FIRST)
            pc["fork_broken"] += first is None
        elif "gt-fork2: handed=" in line:
            second = fields(line, "gt-fork2: ", SECOND)
            if first is None or second is None:
                pc["fork_broken"] += 1
            else:
                both = {**second, **first, "first-us": second["first"]}
                if contradiction(both):
                    pc["fork_broken"] += 1
                else:
                    pc["fork"].append(both)
            first = None
        elif "fork-runs: s=" in line:
            m = RUNS.search(line)
            if not m or int(m[2]) == 0:
                pc["broken"] += not m
                continue
            pc["runs"].append({"frames": int(m[2]), "draws": int(m[3]), "kept": int(m[5]), "thrown": int(m[6]), "could": int(m[7]),
                               "short": {n: int(d) for n, d in re.findall(r"([a-z0-9-]+)=\d+/(\d+)", m[8])}})
        elif "fork-draws: forks=" in line:
            m = DRAWS.search(line)
            if not m:
                pc["broken"] += 1
                continue
            pc["drops"].append({"forks": int(m[1]), "dropped": int(m[3]), "stops": {n.strip(): int(v) for n, v in re.findall(r"([a-z0-9][a-z0-9 -]*?)=(\d+)", m[5])}})
    pc["fork_broken"] += first is not None
    pc["broken"] += pc["fork_broken"]
    return pc


def add_up(lines):
    """Several 30 seconds as one."""
    total = {}
    for f in lines:
        for name, (a, b) in f.items():
            old = total.get(name, (0.0, 0.0))
            total[name] = (old[0] + (a or 0.0), old[1] + (b or 0.0))
    for name in ("began", "began-second", "first-us", "first-second", "cost-ns"):  # No sums: the mean of the lines that have them.
        for_a, for_b = ([f[name][i] for f in lines if f[name][i] is not None] for i in (0, 1))
        total[name] = tuple(sum(v) / len(v) if v else None for v in (for_a, for_b))
    total["workers"] = (max(f["workers"][0] for f in lines), None)
    return total


def ceilings(t):
    """[(change, what, draws in all, note)] of added up lines. A draw count of None: no draws, the note says it all."""
    a = lambda n: t.get(n, (0.0, 0.0))[0]
    b = lambda n: t.get(n, (0.0, 0.0))[1]
    more = lambda name, i: max(0.0, t[name][i] - t["now"][0])
    both = lambda n: a(n) + b(n)
    drops = {n[5:]: v for n, v in t.items() if n.startswith("drop-")}
    stops = {n[5:]: v for n, v in t.items() if n.startswith("stop-")}
    named = lambda of: ", ".join(f"{n} {v[1] * share:.1f}% ({v[0]:.0f} times)" for n, v in sorted(of.items(), key=lambda x: -x[1][1])[:5]) or "it never happened"
    touched = {n: v for n, v in drops.items() if n not in NOT_TOUCHED}
    frames, share = a("frames"), 100.0 / a("draws") if a("draws") else 0.0
    wall = a("s") * 1000.0 * t["workers"][0]
    rows = [
        ("1", "2 workers, the thread keeps a third", more("third", 0), "more than today's shares would hand over, before any loss (so all of 1)"),
        ("1", "3 workers, it keeps a quarter", more("quarter", 0), ""),
        ("1", "4 workers, it keeps a fifth", more("fifth", 0), ""),
        ("1", "today's shares, 512 draws at a time", more("now", 1), ""),
        ("1", "4 workers and 512 draws at a time", more("fifth", 1), ""),
        ("2", "runs of 17 to 24 draws, too", b("short"), "come into reach"),
        ("2", "runs of 2 to 16 draws, too", a("short"), "no two parts of 8 draws: needs another way to split"),
        ("2", "runs go on over labels", b("label"), f"come into reach; labels ended {a('label'):.0f} runs"),
        ("2", "runs go on over flushes", b("flush"), f"flushes ended {a('flush'):.0f} runs"),
        ("2", "over labels, flushes, waits, writes", a("sync"), "all four at once"),
        ("2", "over everything but a flip", a("all"), "draws of short runs only: a long run that grows is not counted"),
        ("3", "workers never stop at a draw", b("stopped"), named(stops)),
        ("3", "the thread disturbs no worker", sum(v[1] for v in touched.values()), named(touched) + ". Each is the first reason only and a ceiling for its repair:"
                                                     " the same draw may change something else behind it"),
        ("3", "a worker goes on where a picture only begins", stops.get("texel-start", (0.0, 0.0))[1], "Thread_Gpu finds nothing to do there and goes on, too"),
        ("3", "other threads' commands wait", drops.get("command", (0.0, 0.0))[1], f"{drops.get('command', (0.0, 0.0))[0]:.0f} hand-overs thrown away for them"),
        ("4", "runs go on over compute steps", b("compute"), f"steps ended {a('compute'):.0f} runs"),
        ("4", "over steps, labels, flushes, ...", a("sync-compute"), f"with the four above; without steps it is {a('sync') * share:.1f}%"),
        ("5", "draws that were done twice", a("redone"), "workers' time, not the thread's"),
        ("5", "draws prepared twice", a("both-prepared"), "a helper's time, not the thread's"),
        ("5", "reading packets for the registers", None, f"{both('replayed') / max(frames, 1.0):.0f} packets, {1000.0 * both('replay-ms') / max(frames, 1.0):.0f} us a frame over all workers; "
                                                         f"{a('copyKiB') / max(frames, 1.0):.0f} KiB of registers copied"),
        ("6", "hand over the rest again", a("again"), f"right away; at the start of the workers' part: {b('again') * share:.1f}% of all draws. Assumed: a worker that had finished or not begun is free at once, "
                                               f"the next draw changes nothing, and the second is not lost, too. Not in it: {a('again-held'):.0f} hand-overs in which a worker was held, so that none was possible"),
        ("6", "keep the half that is done", b("redone"), f"finished draws of hand-overs that were thrown away; of them {a('ready') * share:.1f}% of all draws where only the second worker was late: these are surely right"),
        ("6", "start the workers earlier", drops.get("not-started", (0.0, 0.0))[1],
         f"{drops.get('not-started', (0.0, 0.0))[0]:.0f} hand-overs: first late {a('no-first'):.0f}, second {a('no-second'):.0f}, both {a('no-both'):.0f}"),
    ]
    busy = lambda n: 100.0 * both(n) / wall if wall else 0.0
    each = lambda ms, of: 1000.0 * ms / of if of else 0.0
    notes = [f"hand-overs {a('handed'):.0f} ({a('handed') / max(frames, 1.0):.1f} a frame), thrown away {100.0 * a('dropped') / a('handed') if a('handed') else 0.0:.0f}%, "
             f"cut short {100.0 * a('stopped') / a('handed') if a('handed') else 0.0:.0f}%",
             f"draws given {a('given') * share:.1f}%, kept {b('kept') * share:.1f}%, today's shares without a drop {a('now') * share:.1f}%",
             f"the workers' time: own draws {busy('work-ms'):.0f}%, reading ahead {busy('replay-ms'):.0f}%, done and waiting for the thread {busy('ahead-ms'):.0f}%, "
             f"the rest without work",
             "reading ahead, a hand-over: " + f"the first worker {each(a('replay-ms'), a('handed')):.0f} us, the second {each(b('replay-ms'), a('handed')):.0f} us, "
             f"{both('replayed') / a('handed') if a('handed') else 0.0:.0f} packets (what a copy of the registers in the middle of a run could save)",
             f"the thread waits {each(a('join-ms'), a('kept')):.0f} us at the join of a hand-over that stands and {each(b('join-ms'), a('dropped')):.0f} us at one that is thrown away, "
             f"{1000.0 * (both('join-ms') + a('guard-ms')) / max(frames, 1.0):.0f} us a frame in all; the last was the first worker {a('last'):.0f} times, the second {b('last'):.0f} times",
             f"draws of a hand-over: {b('handed') / a('handed') if a('handed') else 0.0:.0f} on average, {b('dropped') / a('dropped') if a('dropped') else 0.0:.0f} of one that is thrown away",
             "hand-overs thrown away, by the length of the whole run: " + ", ".join(f"{text} {100.0 * b(n) / a(n) if a(n) else 0.0:.0f}% of {a(n):.0f}"
                                                                       for text, n in (("25 to 63 draws", "runs-short"), ("64 to 127", "runs-middle"), ("more", "runs-long"))),
             "the draws lost by them: " + (", ".join(f"{n} {100.0 * v[1] / b('dropped'):.0f}%" for n, v in sorted(drops.items(), key=lambda x: -x[1][1])) if b("dropped") else "none")]
    parts = [n / a("handed") * 100.0 if a("handed") else 0.0 for n in t["never-began"]]
    notes.append(f"never began, because its part was taken back: the first worker in {parts[0]:.0f}% of the hand-overs, the second in {parts[1]:.0f}%. The next times are only of those that did begin")
    for worker, first, began in (("first", "first-us", "began"), ("second", "first-second", "began-second")):
        if t[first][0] is not None:
            notes.append(f"the {worker} worker, from the wake-up to its first own draw: half within {t[first][0]:.0f} us, 90 of 100 within {t[first][1]:.0f} us "
                         f"(to its start: {t[began][0]:.0f} and {t[began][1]:.0f})")
    if None not in t["cost-ns"]:
        gain, cost = a("again") * t["cost-ns"][1] / 1000.0 / max(frames, 1.0), a("again-times") * each(a("join-ms"), a("kept")) / max(frames, 1.0)
        notes.append(f"handing over the rest again, if it could always be done and nothing were lost: {gain:.0f} us a frame off the thread, and its {a('again-times') / max(frames, 1.0):.1f} joins a frame cost about {cost:.0f} us "
                     f"at today's wait: {gain - cost:.0f} us left, before what the hand-overs themselves cost")
        notes.append(f"a draw costs {t['cost-ns'][0] / 1000.0:.1f} us on a worker, {t['cost-ns'][1] / 1000.0:.1f} us on the thread, in the same runs")
    return rows, notes


def older(pc, fight):
    """What the lines of test version 6 can tell."""
    runs = [r for r in pc["runs"] if r["draws"] / r["frames"] >= fight]
    if not runs:
        return []
    draws, frames = sum(r["draws"] for r in runs), sum(r["frames"] for r in runs)
    short = {}
    for r in runs:
        for n, d in r["short"].items():
            short[n] = short.get(n, 0) + d
    out = [f"older lines, {len(runs)} times 5 s: {draws / frames:.0f} draws a frame, workers kept {100.0 * sum(r['kept'] for r in runs) / draws:.1f}%, "
           f"done and thrown away {100.0 * sum(r['thrown'] for r in runs) / draws:.1f}%",
           f"older lines: today's shares without a drop would give {100.0 * sum(r['could'] for r in runs) / draws:.1f}% (could-fork)",
           "older lines: draws in runs under 25, by what ended them: " + (", ".join(f"{n} {100.0 * d / draws:.1f}%" for n, d in sorted(short.items(), key=lambda x: -x[1]) if d) or "none")]
    if pc["drops"]:
        forks = sum(d["forks"] for d in pc["drops"])
        out.append(f"older lines: {sum(d['dropped'] for d in pc['drops'])} of {forks} hand-overs were thrown away (in all fork-draws lines, menus, too)")
    return out


def report(names, pcs, fight):
    lines, tables = [], []
    for name, pc in zip(names, pcs):
        fights = [f for f in pc["fork"] if f["draws"][0] / f["frames"][0] >= fight]
        off = len(fights)
        fights = [f for f in fights if not f["off"][0]]
        off -= len(fights)
        tables.append(add_up(fights) if fights else None)
        lines.append(f"{name}: {len(fights)} times 30 s of fights" + (f", {pc['broken']} line(s) not whole" if pc["broken"] else ""))
        if off:
            lines.append(f"  left out: {off} times 30 s in which the workers were switched off, because one did not come back")
        if not fights and off:
            lines.append("  nothing is left to work with (?)")
        elif not fights:
            lines.append("  no gt-fork: and gt-fork2: lines of a fight: what the changes could reach is not known (?). " +
                         ("They come with test version 7." if not pc["fork"] else f"There are {len(pc['fork'])} with fewer than {fight:.0f} draws a frame."))
        else:
            _, notes = ceilings(tables[-1])
            lines += ["  " + n for n in notes]
            if len(fights) > 1:
                lines.append("  each of them (draws a frame, frames a second: draws kept, thrown away, handed over by 2 / 3 / 4 equal workers): " + "; ".join(
                    f"{x['draws'][0] / x['frames'][0]:.0f}, {x['frames'][0] / x['s'][0] if x['s'][0] else 0.0:.0f}: " + ", ".join(f"{100.0 * v / x['draws'][0]:.0f}%" for v in (x["kept"][1], x["dropped"][1]))
                    + ", " + " / ".join(f"{100.0 * x[n][0] / x['draws'][0]:.0f}%" for n in ("third", "quarter", "fifth")) for x in fights))
        lines += ["  " + n for n in older(pc, fight)]
    known = [t for t in tables if t]
    if not known:
        return "\n".join(lines) + "\n"
    lines += ["", "Draws in reach (1: draws that a rule would hand over, before any loss): draws a frame / percent of all draws / us of the main graphics thread a frame", ""]
    shown = [n for n, t in zip(names, tables) if t] + (["all PCs"] if len(known) > 1 else [])
    lines.append("%-3s%-38s" % ("", "") + "".join("%22s" % n[-20:] for n in shown))
    each = [ceilings(t)[0] for t in known]
    for i, (change, what, _, _) in enumerate(each[0]):
        cells, sums = [], []
        for t, rows in zip(known, each):
            n = rows[i][2]
            if n is None:
                continue
            cell = (n / t["frames"][0], 100.0 * n / t["draws"][0], None if t["cost-ns"][1] is None or change == "5" else n / t["frames"][0] * t["cost-ns"][1] / 1000.0)
            sums.append(cell)
            cells.append(cell)
        if len(known) > 1 and cells:  # Each PC counts the same, however long it played.
            us = [c[2] for c in sums if c[2] is not None]
            cells.append((sum(c[0] for c in sums) / len(sums), sum(c[1] for c in sums) / len(sums), sum(us) / len(us) if us else None))
        lines.append(("%-3s%-38s" % (change, what) + "".join("%22s" % f"{c[0]:.0f} / {c[1]:.1f}% / {'-' if c[2] is None else f'{c[2]:.0f}'}" for c in cells)).rstrip())
        lines += [f"     {n}: {rows[i][3]}" if len(known) > 1 else f"     {rows[i][3]}" for n, rows in zip(shown, each) if rows[i][3]]
    lines += ["", "1 = keep less of a run, more workers, longer pieces. 2 = shorter runs, runs across labels. 3 = workers may do what stops them. 4 = compute steps.",
              "5 = no work twice. 6 = hand-overs that are thrown away. None of these is a gain. Do not add them up: the same draw can be in several."]
    return "\n".join(lines) + "\n"


def main(argv):
    files, fight = [], 1500.0
    args = iter(argv)
    for a in args:
        if a == "--fight":
            fight = float(next(args))
        elif a in ("-h", "--help"):
            print(__doc__)
            return 0
        else:
            files.append(a)
    if not files:
        print(__doc__)
        return 2
    pcs = [read(sys.stdin.read() if n == "-" else open(n, encoding="utf-8", errors="replace").read()) for n in files]
    names = [re.split(r"[/\\]", n)[-1] if n != "-" else "input" for n in files]
    sys.stdout.write(report(names, pcs, fight))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
