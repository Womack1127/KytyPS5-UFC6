#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""reportsheet.py - what do the reports say that the launcher sends by itself? Reads the rows of the reports' sheet.

  python3 reportsheet.py <rows.json or sheet.csv> ["-": standard input] [--min N]

A row is seven texts: time, summary, PC, settings, measurements, start of the log, end of the log (JSON: a list of such lists, or what the Google
Sheets connector gives: {"range": ..., "values": [such lists]}; CSV: as the sheet saves it). Empty texts at a row's end may be missing.
Output: one line for each game; for each PC (and launcher version, with and without Multi-thread rendering) the arms of the speed-ups in testing against "base"; and
the games that ended badly, those with the same cause together. Rows are data that anybody can send: nothing in them is run or printed with control characters.

FPS and 1% low are of the fights. From test version 8 on the launcher's line "whole game" has them for all fights ("all" in the list). Before that a report only has its
heaviest 30 seconds: then they come from those and are marked "~", without a 1% low, and are lower than the game's usual FPS. "no evidence": the launcher's own rules for its measurements
(enough draws, a core of its own, the main graphics thread is the limit) did not hold in any 30 seconds. "long frames": the launcher's count of "hitch:" lines while playing. "draws" and "thread" (the main
graphics thread, percent of a core) are of the heaviest 30 seconds. MT "on, idle": it was on, but the workers were given nothing in those 30 seconds. Arms are compared by the median of their games. With fewer than N games of
each (default 3) that says nothing, and the table says so. When the best game without the speed-up is better than the worst one with it, it may be chance: said, too.

Left out of all FPS: games with try=draw of launcher v1.3.7-test7. That engine left out draws into shadow maps in them, so they did less work.
"""

import csv
import io
import json
import re
import sys
from collections import defaultdict
from statistics import median

ARMS = ("base", "desc", "check", "draw")
LESS_WORK = {("v1.3.7-test7", "draw")}
FIGHT = 1000  # Draws a frame, as in the launcher.
NUMBER = r"(\d+(?:\.\d+)?)"
CODES = {0xC0000005: "access violation", 0xC0000135: "a file of Windows is missing", 0xC0000374: "heap damaged", 0xC0000409: "stopped itself", 0xC00000FD: "stack full", 0x40010004: "ended from outside", 0xCFFFFFFF: "the window stopped answering and was closed",
         321: "the engine's fatal error", 322: "the engine's fatal error", 1: "ended from outside"}


def clean(text):
    return "".join(c if c.isprintable() or c == "\n" else " " for c in str(text).replace("\r", ""))


def load(text):
    """(rows, how many were none)."""
    text = text.lstrip("\ufeff")
    rows = json.loads(text) if text.lstrip().startswith(("[", "{")) else list(csv.reader(io.StringIO(text)))
    if isinstance(rows, dict):
        rows = rows.get("values")
    if not isinstance(rows, list):
        raise ValueError("not a list of rows")
    good, bad = [], 0
    for i, row in enumerate(rows):
        if isinstance(row, list) and len(row) >= 2 and all(isinstance(x, (str, int, float, type(None))) for x in row[:7]):
            row = [clean("" if x is None else x) for x in row[:7]] + [""] * (7 - len(row))
            if "format=" in row[1] or row[1].startswith("TEST"):
                good.append(row)
                continue
            if i == 0:  # The sheet's headline.
                continue
        elif not row:
            continue
        bad += 1
    return good, bad


def short_cpu(text):
    text = re.sub(r"\((?:R|TM|tm)\)|\bCPU\b|\bProcessor\b|\b\w+-Core\b|\bwith Radeon.*|@.*|\(\d+ threads\)|\b\d+th Gen\b|\bIntel\b|\bAMD\b", " ", text)
    return " ".join(text.split()) or "?"


def short_card(pc):
    best = ("?", -1.0)
    for name, rest in re.findall(r"(?m)^GPU \d+:\s*([^,\n]+)(.*)$", pc):
        m = re.search(NUMBER + r" GB", rest)
        gb = float(m[1]) if m else 0.0
        if gb > best[1]:
            best = (" ".join(re.sub(r"\bNVIDIA\b|\bGeForce\b|\bAMD\b|\bRadeon\b|\((?:R|TM)\)", " ", name).split()), gb)
    return best[0] + (f" {best[1]:g} GB" if best[1] > 0 else "")


def cause(*logs):
    """The line behind the last error of the log, as the launcher finds it: long numbers (addresses) become #. None: there is no error in it."""
    why = None
    for log in logs:
        after = False
        for line in log.split("\n"):
            line = line.strip()
            if line.startswith(("--- Error ---", "--- Fatal Error ---")):
                why, after = line, True
            elif line.startswith("Last words") or (after and line):
                why, after = line, False
        if why:
            return re.sub(r"[A-Za-z0-9]*\d[A-Za-z0-9]*", lambda m: "#" if len(m[0]) > 6 else m[0], why)
    return None


def speed(text):
    """(FPS, 1% low in ms or None, windows, whole game?) of the fights, or None: no fight is known."""
    m = re.search(r"(?m)^launcher: whole game: (\d+) of \d+ windows of 30 seconds are fights(.*)$", text)
    if m:
        fps = re.search(r"\| FPS median " + NUMBER, m[2])
        low = re.search(NUMBER + r" ms all fights", m[2]) or re.search(r"1% low " + NUMBER + r" ms median", m[2])
        return (float(fps[1]), float(low[1]) if low else None, int(m[1]), True) if fps else None
    if re.search(r"(?m)^launcher: whole game: ", text):
        return None
    found = [(float(f), float(d)) for d, f in re.findall(r"(?m)^gt-where: first=.*\| draws=" + NUMBER + r" disp=\S+ fps=" + NUMBER + r" looks=", text)]
    fights = [f for f, d in found if d >= FIGHT]
    return (median(fights), None, len(fights), False) if fights else None


def heaviest(text):
    """What the report's own 30 seconds (its first gt-where, gt-fork and hitch lines) say: draws a frame, the thread's percent, long frames in play, were the workers idle, is it evidence?"""
    m = re.search(r"(?m)^gt-where: first=.* cpu=" + NUMBER + r" \|.*\| draws=" + NUMBER + " ", text)
    fork = re.search(r"(?m)^gt-fork: s=.* given=(\d+) ", text)
    long = re.search(r"(?m)^Long frames: (\d+) in play", text)
    return {"draws": f"{float(m[2]):.0f}" if m else "", "thread": f"{float(m[1]):.0f}%" if m else "", "long": long[1] if long else "", "idle": bool(fork) and fork[1] == "0",
            "evidence": not re.search(r"(?m)^launcher: no 30 seconds of this run count as evidence", text)}


def ending(exit_text, why, log_end):
    """(text, bad?)"""
    m = re.fullmatch(r"0x([0-9A-Fa-f]{1,8})", exit_text)
    code = int(m[1], 16) if m else None
    bad = why is not None or (code is not None and (code >= 0x80000000 or code in (321, 322)))
    if bad:
        return (CODES.get(code) or (exit_text if code else "error in the log")), True
    if code == 0 or (code is None and re.search(r"(?m)^Closed by the player", log_end)):
        return "normal", False
    return (CODES.get(code) or exit_text) if code is not None else "not seen", False


def game(row):
    """One row as a dictionary."""
    head = dict(p.split("=", 1) for p in (x.strip() for x in row[1].split("|")) if "=" in p)
    get = lambda name: head.get(name, "").strip() or "?"
    cpu = re.search(r"(?m)^CPU:\s*(.+)$", row[2])
    why = cause(row[6], row[5])
    end, bad = ending(get("exit"), why, row[6])
    g = {"time": row[0], "version": get("launcher"), "arm": get("try"), "mt": get("try-mt"), "ran": get("ran"), "pc": f"{short_cpu(cpu[1]) if cpu else '?'} + {short_card(row[2])}",
         "install": get("install"), "end": end, "bad": bad, "why": why, "exit": get("exit"), "resent": head.get("resent", "").strip(), "locked": head.get("try-locked", "").strip()}
    g["speed"] = speed(row[4])
    g.update(heaviest(row[4]))
    g["restarted"] = row[3].startswith("settings as they are now; the launcher was restarted")
    g["skipped"] = int(head["skipped"]) if re.fullmatch(r"\d{1,6}", head.get("skipped", "")) else 0
    if g["restarted"] and end == "not seen":
        g["end"] = "not seen, launcher restarted"
    g["less"] = (g["version"], g["arm"]) in LESS_WORK
    return g


def table(rows):
    wide = [max(len(r[i]) for r in rows) for i in range(len(rows[0]))]
    return ["  " + "  ".join(c.ljust(w) for c, w in zip(r, wide)).rstrip() for r in rows]


def show(s):
    fps, low, windows, whole = s
    return [("" if whole else "~") + f"{fps:.0f}", f"{low:.1f} ms" if low is not None else "-", f"{windows} x 30 s" + (" (all)" if whole else " (heaviest)")]


def names_of(games):
    """{install: name}: PCs with the same processor and card are told apart by the start of their random number."""
    names, out = defaultdict(set), {}
    for g in games:
        names[g["pc"]].add(g["install"])
    for g in games:
        out.setdefault(g["install"] if g["install"] != "?" else g["pc"], g["pc"] + (f" [{g['install'][:4]}]" if len(names[g["pc"]]) > 1 else ""))
    return out


def report(rows, broken, least):
    tests = sum(r[1].startswith("TEST") for r in rows)
    games = [game(r) for r in rows if not r[1].startswith("TEST")]
    out = [f"{len(games)} game(s)" + (f", {tests} test row(s) left out" if tests else "") + (f", {broken} row(s) that are no report" if broken else "")]
    if not games:
        return "\n".join(out) + "\n"
    names = names_of(games)
    key = lambda g: g["install"] if g["install"] != "?" else g["pc"]
    lines = [["time", "PC", "launcher", "arm", "MT", "ran", "ended", "fight FPS", "1% low", "from", "draws", "thread", "long frames"]]
    notes = 0
    for g in games:
        fps = ["left out *", "", ""] if g["less"] else show(g["speed"]) if g["speed"] else ["no fight", "", ""]
        if g["speed"] and not g["less"] and not g["evidence"]:
            fps[2] += ", no evidence"
        notes += g["less"]
        lines.append([g["time"], names[key(g)], g["version"], g["arm"], {"1": "on, idle" if g["idle"] else "on", "0": "off"}.get(g["mt"], "?"), g["ran"], g["end"] + (f" (sent again, {g['resent']} time(s) shorter)" if g["resent"] else "")] + fps + [g["draws"], g["thread"], g["long"]])
    out += ["", "Games"] + table(lines)
    if notes:
        out.append(f"  * {notes} game(s) with try=draw of test 7: that engine left out draws into shadow maps in them, so their FPS are too good.")
    skipped = sum(g["skipped"] for g in games)
    if skipped:
        out.append(f"  {skipped} more game(s) of these PCs sent no report (skipped=: the day's reports were used up, there was no network, or the form refused them).")
    if any(g["restarted"] for g in games):
        out.append("  launcher restarted: that row's settings are those of the time of sending, perhaps not the game's.")
    out += ["", "Speed-ups in testing, by PC (fights, median of the games)"]
    groups = defaultdict(lambda: defaultdict(list))
    for g in games:
        if g["arm"] in ARMS:
            groups[key(g), g["version"], g["mt"]][g["arm"]].append(g)
    if not groups:
        out.append("  no game had one of the arms " + ", ".join(ARMS))
    for (pc, version, mt), arms in groups.items():
        out.append(f"  {names[pc]}, {version}, Multi-thread rendering {({'1': 'on', '0': 'off'}).get(mt, '?')}")
        use = {a: [g["speed"] for g in arms.get(a, []) if g["speed"] and not g["less"]] for a in ARMS}
        base = [s[0] for s in use["base"]]
        for a in ARMS:
            if not arms.get(a):
                continue
            fps, lows = [s[0] for s in use[a]], [s[1] for s in use[a] if s[1] is not None]
            line = f"    {a:<6}{len(arms[a])} game(s), {len(fps)} with fights"
            if fps:
                line += f": {median(fps):.0f} FPS" + (f", 1% low {median(lows):.1f} ms" if lows else "")
            if a == "draw" and any(g["less"] for g in arms[a]):
                line += " (test 7: left out, see *)"
            elif a != "base":
                if len(fps) < least or len(base) < least:
                    line += f" - too few games to say ({least} of each are needed)"
                else:
                    line += f" - {100.0 * (median(fps) / median(base) - 1.0):+.1f}% against base" + (", but the games overlap: it may be chance" if min(fps) <= max(base) and max(fps) >= min(base) else "")
            out.append(line)
        locked = {g["locked"] for g in games if key(g) == pc and g["version"] == version and g["locked"]}
        if locked:
            out.append("    switched off for good there: " + "; ".join(sorted(locked)))
    bad = defaultdict(list)
    for g in games:
        if g["bad"]:
            bad[g["why"] or "no error in the log", g["exit"]].append(g)
    out += ["", f"Games that ended badly: {sum(map(len, bad.values()))}"]
    for (why, code), those in sorted(bad.items(), key=lambda x: (-len(x[1]), x[0])):
        out.append(f"  {len(those)} x {code} ({those[0]['end']}): {why[:200]}")
        for g in those:
            out.append(f"      {g['time']}  {names[key(g)]}, {g['version']}, arm {g['arm']}, ran {g['ran']}")
    return "\n".join(out) + "\n"


def main(argv):
    files, least = [], 3
    args = iter(argv)
    for a in args:
        if a == "--min":
            least = max(1, int(next(args)))
        elif a in ("-h", "--help"):
            print(__doc__)
            return 0
        else:
            files.append(a)
    if len(files) != 1:
        print(__doc__)
        return 2
    text = sys.stdin.read() if files[0] == "-" else open(files[0], encoding="utf-8", errors="replace", newline="").read()
    try:
        rows, broken = load(text)
    except (ValueError, csv.Error) as e:
        print(f"not a sheet of reports: {e}", file=sys.stderr)
        return 1
    sys.stdout.write(report(rows, broken, least))
    return 0


if __name__ == "__main__":
    csv.field_size_limit(10_000_000)
    sys.exit(main(sys.argv[1:]))
