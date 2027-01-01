#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""forkread.py - what a player's log says about Multi-thread rendering, in plain words.

    python forkread.py paste.txt            (or - for standard input)
    python forkread.py play.log --min-draws 3000    only intervals with that many draws a frame (fights, no menus)

Takes any text that holds "fork-runs:" and "fork-draws:" lines: other lines around them, quote marks, wrapped or cut
lines, any language. Standard library only. The numbers are read, never executed; text from the log is printed as is
only where it is one of the engine's short reasons.

How the numbers are to be read:
 - fork-runs: everything is of that interval alone. draws = gpu-thread + workers-kept. thrown-away draws were done
   again by the graphics thread and are inside gpu-thread already, so they are never added. Every draw is in a run or
   under not-forkable, and every run is of one length and has one end: a line whose parts do not add up is not counted.
   could-fork is a ceiling from the length of the runs alone.
 - fork-draws: most fields are of the interval, but fed, left and taken-back count since the game started: the
   difference to the line before is used. dropped-draws are inside gpu-thread-draws already (done twice).
 - "not forked" in both lines counts looks at a run, not runs and not draws.
"""

import argparse
import itertools
import re
import sys

BUCKETS = {"1": (1, 1), "2-7": (2, 7), "8-23": (8, 23), "24-31": (24, 31), "32-63": (32, 63), "64+": (64, 1 << 62)}
HEAD = ("s", "frames", "draws", "gpu-thread", "workers-kept", "thrown-away", "min-run", "long-enough", "long-missed",
        "could-fork")
SINCE_START = ("fed", "left", "taken-back")
OLD_HEAD = ("forks", "worker-draws", "gpu-thread-draws", "whole-runs", "dropped-forks", "dropped-draws") + SINCE_START
WORDS = {
    "dispatch": "a compute dispatch", "dispatch-indirect": "a compute dispatch with its size in memory",
    "cs-flush": "a wait for compute work (event 07)", "gs-flush": "a wait for geometry work (event 0f)",
    "ps-flush": "a wait for pixel work (event 10)", "cbdb-flush": "a flush of colour and depth (event 16)",
    "cb-flush": "a colour flush (event 31)", "db-flush": "a depth flush (event 2a)",
    "db-meta-flush": "a flush of depth metadata (event 2c)", "cb-meta-flush": "a flush of colour metadata (event 2e)",
    "occlusion-query": "an occlusion query (event 39)", "event-eop": "an end-of-pipe write (packet 47)",
    "event-eos": "an end-of-shader write (packet 48)", "release-mem": "an end-of-pipe label write (RELEASE_MEM)",
    "acquire-mem": "a cache flush in its native form (ACQUIRE_MEM, packet 58)",
    "draw-auto": "a draw without an index buffer", "draw-multi-instanced": "an indexed draw with object ids (packet 3a)",
    "draw-indirect": "an indirect draw", "draw-index-indirect": "an indirect indexed draw",
    "draw-indirect-multi": "a multi draw", "draw-index-indirect-multi": "an indexed multi draw",
    "context-state": "a register save or restore", "clear-state": "a register reset (CLEAR_STATE)",
    "reset": "a reset of all registers", "set-base": "a new base address for indirect arguments",
    "write-data": "a memory write (WRITE_DATA)", "copy-data": "a small copy (COPY_DATA)",
    "dma-data": "a memory copy (DMA_DATA)", "wait-reg": "a wait for a memory value", "wait-reg-64": "a wait for a 64-bit memory value",
    "indirect-buffer": "a jump to another command buffer", "cond-exec": "commands the game may skip (COND_EXEC)",
    "predicated": "a packet the game may skip (predication)", "set-predication": "a predication switch",
    "flip": "the end of the frame", "flip-marker": "the end of the frame (marker)",
    "end-of-submission": "the end of what the game sent", "end-of-buffer": "the end of a called command buffer",
}


STOPS = {
    "register table before its part": "register values a thread could not read, in the graphics thread's part; shared out for nothing",
    "packet before its part": "a packet a thread did not know, in the graphics thread's part; shared out for nothing",
}


def read(name):
    data = sys.stdin.buffer.read() if name == "-" else open(name, "rb").read()
    if data[:2] in (b"\xff\xfe", b"\xfe\xff"):
        return data.decode("utf-16", "replace")
    return data.decode("utf-8-sig", "replace")


def fields(text):
    """The name=number pairs of a text that holds nothing else (ValueError: something else is in it)."""
    token = r"\s*([^=|:]+?)=(\d+(?:\.\d+)?(?:/\d+)?)(?: ms)?(?=\s|$)"
    if not re.fullmatch(f"(?:{token})*[\\s`;]*", text):
        raise ValueError("cut off")
    return [(k.strip(), v) for k, v in re.findall(token, text)]


def pairs(section):
    out = {}
    for name, value in fields(section):
        if "/" not in value:
            raise ValueError(name)
        a, b = value.split("/")
        out[name] = (int(a), int(b))
    return out


def parse_runs(text):
    """One whole fork-runs line. ValueError: something is missing or does not add up."""
    found = re.search(r" \| end(?![-\w])", text)
    if not found:
        raise ValueError("cut off")
    if re.search(r"=\d+[.,'\u202f\u2009]\d{3}", text) or "\\|" in text:
        raise ValueError("not as the engine wrote it: something put separators into the numbers or marks into the text")
    body = text[:found.start()]
    parts = {}
    for part in body.split(" | "):
        key = "head" if not parts else part.split(":")[0].split("(")[0].strip()
        parts[key] = part
    line = dict(fields(parts["head"]) + fields(parts.pop([k for k in parts if k.startswith("min-run")][0])))
    line = {k: float(line[k]) if k == "s" else int(line[k]) for k in HEAD}
    line["other"] = {k: int(v) for k, v in fields(parts["not-forkable"].partition(":")[2])}
    line["runs"] = pairs(parts["runs"].partition(":")[2])
    line["ends"] = pairs(parts["ended-by"].partition(":")[2])
    line["why"] = {k: int(v) for k, v in fields(parts.get("not-forked", "").partition(":")[2])}
    # The engine counts these together, so in an undamaged line they agree to the last digit.
    runs, ends = line["runs"], line["ends"]
    in_runs, length = sum(d for _, d in runs.values()), line["long-enough"] + line["long-missed"]
    if (line["draws"] != line["gpu-thread"] + line["workers-kept"] or set(runs) != set(BUCKETS)
            or line["draws"] != in_runs + sum(line["other"].values())
            or length > in_runs or not line["workers-kept"] <= line["long-enough"]
            or any(not low * n <= d <= high * n for (low, high), (n, d) in ((BUCKETS[k], runs[k]) for k in runs))
            or line["could-fork"] > line["long-enough"]
            or sum(n for n, _ in runs.values()) != sum(n for n, _ in ends.values())
            or in_runs - length != sum(d for _, d in ends.values())):
        raise ValueError("the numbers do not add up")
    return line


def parse_draws(text):
    line = dict(fields(text.partition(" | ")[0]))
    if any(k not in line for k in OLD_HEAD):
        raise ValueError("cut off")
    line = {k: int(line[k]) for k in OLD_HEAD}
    stops = re.search(r"stops:(.*?)(?:\||$)", text)
    line["stops"] = {k: int(v) for k, v in fields(stops.group(1) if stops else "")}
    return line


def find(text):
    """(kind, line number, parsed line or None, what is wrong) for every fork line of the text."""
    text = re.sub("[\u200b\u200c\u200d\u2060\ufeff]", "", text).replace("\u00a0", " ")
    lines = text.splitlines()
    for i, raw in enumerate(lines):
        for hit in re.finditer(r"fork-(runs|draws): (?=s=|forks=)", raw):
            kind, rest = hit.group(1), raw[hit.end():]
            rest = re.split(r"fork-(?:runs|draws): ", rest)[0]
            parse = parse_runs if kind == "runs" else parse_draws
            done, wrong = None, "cut off"
            # As it stands, then with the lines behind it (a page or an editor wrapped it, at a space or not).
            more = []
            for extra in lines[i + 1:i + 7]:  # (Six pieces are enough for a Discord or GitHub box.)
                if re.search(r"fork-(runs|draws)", extra):
                    break
                more.append(re.sub(r"^[>\s]+", "", extra))
            for count in range(len(more) + 1):
                for glues in itertools.product(("", " "), repeat=count):
                    try:
                        done = parse(rest + "".join(a + b for a, b in zip(glues, more)))
                        break
                    except (ValueError, KeyError, IndexError) as error:
                        if str(error).startswith(("the numbers", "not as")):
                            wrong = str(error)
                if done or (kind == "draws" and count == 2):
                    break
            yield kind, i + 1, done, None if done else wrong


def percent(part, whole):
    return f"{100.0 * part / whole:.1f} %" if whole else "-"


def add_up(lines):
    total = {k: sum(x[k] for x in lines) for k in HEAD}
    total["min-run"] = lines[0]["min-run"]
    for key in ("other", "why"):
        total[key] = {}
        for x in lines:
            for name, n in x[key].items():
                total[key][name] = total[key].get(name, 0) + n
    for key in ("runs", "ends"):
        total[key] = {}
        for x in lines:
            for name, (n, d) in x[key].items():
                a, b = total[key].get(name, (0, 0))
                total[key][name] = (a + n, b + d)
    return total


def show(line, out, together=False):
    draws = line["draws"]
    fps = line["frames"] / line["s"] if line["s"] else 0
    per_frame = f"{draws / line['frames']:.0f} draws a frame" if line["frames"] else "no frame ended"
    out(f"  {line['s']:.1f} s, {fps:.1f} fps, {per_frame}")
    def row(text, part, note=""):
        out(f"  {text + ':':<44}{percent(part, draws):>7}{note}")
    row("Draws done by the extra threads", line["workers-kept"])
    row("At the very most, by the runs' length alone", line["could-fork"], "  (pass changes, drops, a waiting picture: not taken off)")
    row("Draws in runs long enough to share", line["long-enough"])
    if line["long-missed"]:
        row(f"In other runs of {line['min-run']} or more", line["long-missed"], "  (no look found enough draws ahead; the line does not say why)")
    if line["thrown-away"]:
        row("Done by them, thrown away and done again", line["thrown-away"], "  (not in the first line)")
    if line["other"]:
        names = ", ".join(f"{k} {n}" for k, n in sorted(line["other"].items(), key=lambda x: -x[1]))
        row("Draws of a kind that is never shared out", sum(line["other"].values()), f"  ({names})")
    out("  Runs by length, and their share of the draws: " +
        ", ".join(f"{k}: {n} ({percent(d, draws)})" for k, (n, d) in line["runs"].items() if n))
    ends = sorted(line["ends"].items(), key=lambda x: (-x[1][1], -x[1][0], x[0]))
    if ends:
        out("  What cuts runs short, the worst first (only the first thing behind each run is known):")
        for name, (n, d) in ends[:3]:
            out(f"    {name}: {WORDS.get(name, 'see forkRuns.h')}; ended {n} runs, {d} draws ({percent(d, draws)}) sit in the short ones")
    if line["why"]:
        out(("  Nothing was shared out" if not together else "  In some intervals nothing was shared out") + ". Why, by looks at a run: " +
            ", ".join(f"{k} {n}" for k, n in sorted(line["why"].items(), key=lambda x: -x[1])[:5]))


def main():
    parser = argparse.ArgumentParser(description="Reads the fork-runs: and fork-draws: lines of a player's log.")
    parser.add_argument("log", help="text file with the pasted lines or the whole log, - for standard input")
    parser.add_argument("--min-draws", type=float, default=0, metavar="N", help="only intervals with N or more draws a frame")
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    out = print
    good, old, seen, before = [], [], set(), None
    wrong = twice = small = 0
    for kind, number, line, error in find(read(args.log)):
        if line is None:
            wrong += 1
            out(f"Text line {number}: a fork-{kind} line that is not counted ({error}).")
            continue
        key = (kind, repr(line))
        if key in seen:
            twice += 1
            continue
        seen.add(key)
        if kind == "draws":
            # Since-start fields: the difference to the line before. The first line has none, nor has one with
            # smaller numbers (the game was started again).
            again = before is not None and all(line[k] >= before[k] for k in SINCE_START)
            line["since"] = {k: line[k] - before[k] for k in SINCE_START} if again else None
            before = line
            old.append(line)
        elif line["frames"] == 0 or line["draws"] < args.min_draws * line["frames"]:
            small += 1
        else:
            good.append(line)
            out(f"Interval {len(good)} (text line {number})")
            show(line, out)
    if good:
        out(f"\nAll {len(good)} intervals together")
        show(add_up(good), out, len(good) > 1)
        rates = [x["draws"] / x["frames"] for x in good]
        if max(rates) > 1.4 * min(rates):
            out(f"  (The intervals differ, {min(rates):.0f} to {max(rates):.0f} draws a frame: a menu may be among them. --min-draws N leaves")
            out("  intervals with fewer than N out.)")
        out("  (Taking one of these away makes runs longer only where nothing else that ends a run stands right behind it.)")
    if old:
        kept, own, again = (sum(x[k] for x in old) for k in ("worker-draws", "gpu-thread-draws", "dropped-draws"))
        out(f"\nfork-draws lines: {len(old)}")
        if not good:
            out(f"  Draws done by the extra threads: about {percent(kept, kept + own)} (some draws of the graphics thread are missing in")
            out("  these lines, so the true share is lower). What ends the runs is not in them: that needs a build with fork-runs lines.")
        out(f"  Shared out {sum(x['forks'] for x in old)} times, {sum(x['dropped-forks'] for x in old)} of them for nothing; "
            f"{again} draws thrown away (done again, already counted).")
        steps = [x["since"] for x in old if x["since"]]
        if steps:
            fed, left, back = (sum(x[k] for x in steps) for k in SINCE_START)
            out(f"  From the first of them to the last: {fed} draws had their resources prepared ahead (fed), {left} times a thread was")
            out(f"  left waiting, {back} jobs were taken back. (These three count since the game started: the steps between lines.)")
        else:
            out("  fed, left and taken-back count since the game started: one line alone says nothing about its interval.")
        stops = {}
        for x in old:
            for name, n in x["stops"].items():
                stops[name] = stops.get(name, 0) + n
        stops.pop("end", None)  # The normal case: the extra threads did all of their part.
        if stops:
            out("  Why they stopped early: " + ", ".join(f"{k} {n}" for k, n in sorted(stops.items(), key=lambda x: -x[1])[:5]))
            for name in STOPS:
                if name in stops:
                    out(f"    {name}: {STOPS[name]}")
    if twice:
        out(f"\nPasted twice, counted once: {twice}")
    if small:
        out(f"\nIntervals left out: {small} (no frame ended in them, or fewer draws a frame than asked for)")
    if not good and not old:
        out("No whole fork-runs line in this text. Is Multi-thread rendering on (it needs 8 threads and 6 cores), and does the "
            "text hold whole lines, up to \"| end\"?")
    return 0 if good or old else 1


if __name__ == "__main__":
    sys.exit(main())
