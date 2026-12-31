#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""gtwhere.py - reads "gt-where:", "gt-cache:", "gt-buffers:", "gt-draw:", "gt-stops:" and "fork-runs:" lines out of pasted logs and fills in the table that
decides whether the main graphics thread is split in two (study of 27 December: a second stage).

  python3 gtwhere.py <log or paste> [<another PC's> ...] [--fight N] [--cores 8,6]

Each file is one PC. Only lines of fights count: at least N draws a frame (default 2000; a fight has about 4,000, menus have
few). --cores: physical cores of the PCs, in the files' order, where the log does not say it ("core reserve:"). "-": standard
input. Lines are data: nothing in them is run, and a line that is not whole is left out and counted.

A gt-where line whose thread had no core for much of its work is refused: its CPU time has to be at least 85% of the time in which
it did not wait. A thread that stands still in between is seen many times at one place, and such lines differ by 7 points.

The rules, as they were agreed on before there was a log. Answered only by a PC with at least 3 lines of fights that are not refused:
  A  split it      at least 3 PCs, one of them with 6 cores: first at least 20% and wait under 25% on all; under 1,000 stops a frame
  B  longer runs   most draws are in runs of fewer than 25 draws that end at a flush
  N  no split      wait over 25%, or first under 10% while the draw workers have most draws already
"first" is what a first stage could take (regs + tests + find) of the time that is no wait. A "stop": a first stage would have to
wait for the bytes of a register, vertex or shader table (gtStops.h says how they are counted, and which reads and writes are not:
so the number is no limit for all stops, up or down). "hits": tables read whose bytes, or only whose memory page, a write changes
that is still in the queue, or still on the card.

"gt-cache:" (from test version 7 on) splits cache= of the gt-where line in front of it, see gtWhere.h. It has no rule. The table then also says
what a look-up costs on average: a part's time in a frame by the number of things that it had to make ready. That is the thread's time with
everything in it (uploads, new pictures), not the time of a usual one. Logs of test version 6 have no such lines: "?", or no rows at all.
"gt-buffers:" splits its buffers= once more and says why look-ups of buffers miss (tools/gtdecide.py applies the study's rules to it). "gt-draw:" splits
record= and says why the targets of a draw were looked up again. Counts are for each frame, only maps= is for the whole 30 seconds. A log without them has "?" or no rows for them, too.
"gt-fork:" and "gt-fork2:" (Multi-thread rendering only) say what became of the draws that were handed to the workers. forkwhat.py makes more of them.
"""

import re
import sys

import forkwhat

NUMBER = r"([0-9]+(?:\.[0-9]+)?|\?)"
WHERE = re.compile(r"gt-where: first=(\S+) wait=(\S+) cpu=(\S+) \| (.+?) \| (.+?) \| draws=(\S+) disp=(\S+) fps=(\S+) looks=(\d+)\s*$")
THOUSANDS = r"([0-9]+(?:\.[0-9]+|k)?|\?)"
TABLE = r"%s stops=%s queue=%s/%s card=%s/%s" % ((THOUSANDS,) * 6)
STOPS = re.compile(r"gt-stops: stops=%s \| regs=%s \| vertex=%s \| shader=%s \| writes=%s by-address=%s looked=%s\s*$" % (THOUSANDS, TABLE, TABLE, TABLE, THOUSANDS, THOUSANDS, NUMBER))
PARTS = ("targets", "textures", "views", "buffers", "bda", "pipeline", "rest")
COUNTS = ("buf", "buf_kept", "vtx", "tex", "tex_kept", "rt", "rt_kept", "pso", "pso_kept")
CACHE = re.compile(r"gt-cache: cache=%s %s \| buf=%s/%s vtx=%s tex=%s/%s rt=%s/%s pso=%s/%s\s*$" % (
    (r"([0-9]+\.[0-9])", " ".join(p + r"=([0-9]+\.[0-9])" for p in PARTS)) + (r"([0-9]+)",) * 9))
BUFFER_PARTS = ("range", "miss", "make", "slow", "written", "vi")
BUFFER_COUNTS = ("map", "dead", "back", "both", "new", "void", "maps", "slows", "vis")
SHARE, COUNT = r"([0-9]+\.[0-9])", r"([0-9]+(?:\.[0-9])?)"
BUFFERS = re.compile(r"gt-buffers: all=%s %s \| %s made=%s/%s gone=%s newKiB=%s\s*$" % (
    (SHARE, " ".join(f"{p}={SHARE}" for p in BUFFER_PARTS), " ".join(f"{c}={COUNT}" for c in BUFFER_COUNTS)) + (COUNT,) * 4))
BUFFER_FIELDS = tuple("b_" + n for n in BUFFER_PARTS + BUFFER_COUNTS + ("made", "made_elsewhere", "gone", "newKiB"))
REFUSED = ("none", "regs", "slots", "images", "tick", "gc", "clear", "off")
DRAW = re.compile(r"gt-draw: record=%s bind=%s cmds=%s \| refused %s \| color missed=%s last8=%s stale=%s\s*$" % (
    (SHARE,) * 3 + (" ".join(f"{r}={COUNT}" for r in REFUSED),) + (COUNT,) * 3))
DRAW_FIELDS = ("d_bind", "d_cmds") + tuple("d_" + r for r in REFUSED) + ("d_missed", "d_last8", "d_stale")
RUNS = re.compile(r"fork-runs: s=([0-9.]+) frames=(\d+) draws=(\d+) gpu-thread=(\d+) workers-kept=(\d+) .*ended-by\(runs/draws-in-short-runs\):(.*?)(?: \||$)")
CORES = re.compile(r"core reserve: (\d+) physical cores")
WORK = ("regs", "tests", "find", "start", "cache", "record", "events", "fork")
WAITS = ("idle", "card", "upload", "join", "cap", "other")
KINDS = ("regs", "vertex", "shader")
PCS, LINES, CORE = 3, 3, 85.0  # What rule A asks for; the least CPU time, in percent of the time that is no wait.
FLUSHES = ("cs-flush", "gs-flush", "ps-flush", "cbdb-flush", "cb-flush", "db-flush", "db-meta-flush", "cb-meta-flush", "acquire-mem")


def number(text):
    return None if text == "?" else 1000.0 * float(text[:-1]) if text.endswith("k") else float(text)


def pairs(text, names):
    found = dict(re.findall(r"([a-z-]+)=([0-9.]+)", text))
    return {n: float(found[n]) for n in names} if all(n in found for n in names) else None


def same(rounded, exact):
    """Whether a share with one digit can be that share of the gt-where line, which rounds more."""
    return abs(rounded - exact) <= (0.05 if rounded < 9.95 else 0.5) + 0.051


def read(text):
    """One PC's lines: {"where": [...], "stops": [...], "runs": [...], "cores": n or None, "broken": lines that are not whole}."""
    forks = forkwhat.read(text)
    pc = {"where": [], "stops": [], "runs": [], "cores": None, "forks": forks["fork"], "broken": forks["fork_broken"]}
    last = None  # The gt-where line in front of a gt-stops line: the same 30 seconds.
    lost = False  # The gt-where line in front is not whole: a gt-cache line behind it is of those 30 seconds, and of no others.
    for line in text.splitlines():
        m = CORES.search(line)
        if m:
            pc["cores"] = int(m[1])
        if "gt-where: first=" in line:
            last, lost = None, True
            m = WHERE.search(line)
            work, waits = (pairs(m[4], WORK), pairs(m[5], WAITS)) if m else (None, None)
            if not m or not work or not waits:
                pc["broken"] += 1
                continue
            last = {"first": float(m[1]), "wait": float(m[2]), "cpu": number(m[3]), "draws": float(m[6]), "disp": float(m[7]), "fps": float(m[8]),
                    "looks": int(m[9]), **work, **waits}
            pc["where"].append(last)
            lost = False
        elif "gt-cache: cache=" in line:
            m = CACHE.search(line)
            v = [float(x) for x in m.groups()] if m else []
            # Its gt-where line is the one in front of it. In a paste sorted by name: the first one without, in the same order.
            rows = ([last] if last else []) + pc["where"]
            row = next((w for w in rows if "buf" not in w and same(w["cache"], v[0])), None) if m and not lost else None
            if row is None or abs(sum(v[1:8]) - v[0]) > 0.45:
                pc["broken"] += 1
                continue
            row.update(zip(PARTS + COUNTS, v[1:]))
        elif "gt-buffers: all=" in line or "gt-draw: record=" in line:
            # The same for the two behind it: all= is the gt-cache line's buffers=, record= is the gt-where line's.
            buffers = "gt-buffers: all=" in line
            fields = BUFFER_FIELDS if buffers else DRAW_FIELDS
            m = (BUFFERS if buffers else DRAW).search(line)
            v = [float(x) for x in m.groups()] if m else []
            fits = (lambda w: "buf" in w and abs(w["buffers"] - v[0]) < 0.001) if buffers else (lambda w: same(w["record"], v[0]))
            rows = ([last] if last else []) + pc["where"]
            row = next((w for w in rows if fields[0] not in w and fits(w)), None) if m and not lost else None
            if row is None or (sum(v[1:7]) - v[0] > 0.3501 if buffers else abs(v[1] + v[2] - v[0]) > 0.1501):
                pc["broken"] += 1
                continue
            row.update(zip(fields, v[1:]))
        elif "gt-stops: stops=" in line:
            m = STOPS.search(line)
            if not m:
                pc["broken"] += 1
                continue
            v = [number(x) for x in m.groups()]
            row = {"draws": last["draws"] if last else None, "stops": v[0], "writes": v[19], "by_address": v[20], "looked": v[21]}
            for i, kind in enumerate(KINDS):
                row[kind], row["stops_" + kind], *row["hits_" + kind] = v[1 + 6 * i:7 + 6 * i]
            pc["stops"].append(row)
            last = None
        elif "fork-runs: s=" in line:
            m = RUNS.search(line)
            if not m or int(m[2]) == 0:
                pc["broken"] += 0 if m else 1
                continue
            short = {n: int(d) for n, d in re.findall(r"([a-z0-9-]+)=\d+/(\d+)", m[6])}
            pc["runs"].append({"frames": int(m[2]), "draws": int(m[3]), "kept": int(m[5]), "flush": sum(short.get(n, 0) for n in FLUSHES), "short": sum(short.values())})
    return pc


def mean(rows, get, weight):
    rows = [(get(r), weight(r)) for r in rows if get(r) is not None]
    total = sum(w for _, w in rows)
    return sum(v * w for v, w in rows) / total if total else None


def total(values):
    values = list(values)
    return None if any(v is None for v in values) else sum(values)


def had_core(line):
    """Whether the thread ran for most of the time in which it did not wait. (Not known: yes.)"""
    return line["cpu"] is None or line["cpu"] >= CORE / 100.0 * (100.0 - line["wait"])


def sum_up(pc, fight):
    """The numbers of one PC, over its lines of fights. None: not in the log."""
    fights = [w for w in pc["where"] if w["draws"] >= fight and w["looks"] > 0]
    where = [w for w in fights if had_core(w)]
    stops = [s for s in pc["stops"] if s["looked"] and (s["draws"] is None or s["draws"] >= fight) and not (s["draws"] is None and s["vertex"] / 2 < fight)]
    runs = [r for r in pc["runs"] if r["draws"] / r["frames"] >= fight]
    looks, looked = (lambda w: w["looks"]), (lambda s: s["looked"])
    forks = [f for f in pc["forks"] if f["draws"][0] / f["frames"][0] >= fight and not f["off"][0]]  # (off: a worker did not come back.)
    out = {"cores": pc["cores"], "lines": len(where), "refused": len(fights) - len(where), "stop_lines": len(stops), "run_lines": len(runs), "broken": pc["broken"]}
    for name in ("first", "wait", "cpu", "fps", "draws", "disp") + WORK + WAITS:
        out[name] = mean(where, lambda w, n=name: w[n], looks)
    # The split of cache=, from the lines that have one.
    split = [w for w in where if "buf" in w]
    out["split_lines"] = len(split)
    for name in PARTS + COUNTS:
        out[name] = mean(split, lambda w, n=name: w[n], looks)
    for key, fields in (("buffer_lines", BUFFER_FIELDS), ("draw_lines", DRAW_FIELDS)):
        rows = [w for w in where if fields[0] in w]
        out[key] = len(rows)
        for name in fields:
            out[name] = mean(rows, lambda w, n=name: w[n], looks)
    out["b_rest"] = None if out["b_vi"] is None else mean([w for w in where if "b_vi" in w], lambda w: max(0.0, w["buffers"] - sum(w["b_" + p] for p in BUFFER_PARTS)), looks)
    # Nanoseconds of the thread for each thing: the part's time in all these frames, by their number.
    for name, part, things in (("ns_buffer", "buffers", ("buf", "vtx")), ("ns_texture", "textures", ("tex",)), ("ns_target", "targets", ("rt",)), ("ns_pipeline", "pipeline", ("pso", "disp"))):
        time = sum(w[part] / 100.0 * 1e9 * w["looks"] for w in split)
        number_of = sum(sum(w[t] for t in things) * w["fps"] * w["looks"] for w in split)
        out[name] = time / number_of if number_of else None
    # Time in which the thread had work and no core, or stood at a lock without a name.
    out["off"] = max(0.0, 100.0 - out["wait"] - out["cpu"]) if out["cpu"] is not None else None
    for name in ("stops", "by_address") + tuple("stops_" + k for k in KINDS):
        out[name] = mean(stops, lambda s, n=name: s[n], looked)
    for name, i in (("queue", 0), ("queue_page", 1), ("card", 2), ("card_page", 3)):
        out["hits_" + name] = mean(stops, lambda s, i=i: total(s["hits_" + k][i] for k in KINDS), looked)
    out["tables"] = mean(stops, lambda s: total(s[k] for k in KINDS), looked)
    out["fork_lines"] = len(forks)
    fork = forkwhat.add_up(forks) if forks else None
    for name, field, i in (("f_now", "now", 0), ("f_given", "given", 0), ("f_kept", "kept", 1), ("f_dropped", "dropped", 1), ("f_stopped", "stopped", 1), ("f_redone", "redone", 0)):
        out[name] = 100.0 * fork[field][i] / fork["draws"][0] if fork else None
    draws = sum(r["draws"] for r in runs)
    out["kept"] = 100.0 * sum(r["kept"] for r in runs) / draws if draws else None
    out["flush"] = 100.0 * sum(r["flush"] for r in runs) / draws if draws else None
    return out


def rules(pcs):
    """Each rule's conditions: (rule, condition, True / False / None for not known, what was found)."""
    def every(name, test):
        values = [p[name] for p in pcs]
        return None if any(v is None for v in values) or not values else all(test(v) for v in values)

    def some(name, test):
        values = [p[name] for p in pcs if p[name] is not None]
        return any(test(v) for v in values) if values else None
    # Only PCs with enough lines answer rule A. Fewer PCs than PCS: not known, unless one of them says no.
    full = [p for p in pcs if p["lines"] >= LINES]
    many = True if len(full) >= PCS else None
    six = True if any(p["cores"] == 6 for p in full) else None

    def all_full(name, test):
        values = [p[name] for p in full]
        return False if any(v is not None and not test(v) for v in values) else None if None in values or not values else True
    show = lambda name, unit="": ", ".join("?" if p[name] is None else f"{p[name]:.1f}{unit}" for p in pcs) or "?"
    low = None if every("first", lambda v: True) is None or every("kept", lambda v: True) is None else all(p["first"] < 10.0 and p["kept"] > 50.0 for p in pcs)
    return [
        ("A", f"{PCS} PCs or more with {LINES} lines of fights or more", many, ", ".join(str(p["lines"]) for p in pcs)),
        ("A", "one of them has 6 cores", six, ", ".join(str(p["cores"] or "?") for p in pcs)),
        ("A", "first at least 20% on all", all_full("first", lambda v: v >= 20.0), show("first", "%")),
        ("A", "wait under 25% on all", all_full("wait", lambda v: v < 25.0), show("wait", "%")),
        ("A", "under 1,000 stops a frame (of the reads counted)", all_full("stops", lambda v: v < 1000.0), show("stops")),
        ("B", "most draws are in short runs that end at a flush", every("flush", lambda v: v > 50.0), show("flush", "%")),
        ("N", "wait over 25%", some("wait", lambda v: v > 25.0), show("wait", "%")),
        ("N", "first under 10%, and the workers have most draws", low, f"{show('first', '%')}; {show('kept', '%')}"),
    ]


def verdict(table):
    of = lambda rule: [ok for r, _, ok, _ in table if r == rule]
    if any(ok is True for ok in of("N")):
        return "N: no split. The waits are the work, or the workers have the draws already."
    if all(ok is True for ok in of("A")):
        return "A: split it (when the reading task of the study says that a first stage can know what a step writes)."
    if all(ok is True for ok in of("B")):
        return "B: let the workers' runs go on over flushes."
    if any(ok is None for r in "AB" for ok in of(r)):
        return "open: something is not known yet (see the ?)."
    return "none of the rules holds: no split for now."


SPLIT = (("  color and depth targets", "targets", "%"), ("  textures", "textures", "%"), ("  samplers (and new views)", "views", "%"), ("  buffers", "buffers", "%"),
         ("  pass for reads by address", "bda", "%"), ("  pipelines", "pipeline", "%"), ("  rest (compute steps)", "rest", "%"),
         ("  buffers of shaders a frame", "buf", ""), ("    by the short way", "buf_kept", ""), ("  vertex and index buffers", "vtx", ""), ("  textures a frame", "tex", ""),
         ("    in a set that stood", "tex_kept", ""), ("  targets set a frame", "rt", ""), ("    as the draw before", "rt_kept", ""), ("  draws' pipelines a frame", "pso", ""),
         ("    by the short key", "pso_kept", ""), ("  for each buffer", "ns_buffer", " ns"), ("  for each texture", "ns_texture", " ns"),
         ("  for each target", "ns_target", " ns"), ("  for each pipeline", "ns_pipeline", " ns"))
BUFFER_SPLIT = (("    how far a missed one is mapped", "b_range", "%"), ("    finding a missed one", "b_miss", "%"), ("    making Buffers", "b_make", "%"),
                ("    binding behind a miss", "b_slow", "%"), ("    binding written ones", "b_written", "%"), ("    vertex, index: miss or new", "b_vi", "%"),
                ("    the rest (hits, copies)", "b_rest", "%"), ("    misses: memory map changed", "b_map", ""), ("    misses: Buffer gone", "b_dead", ""),
                ("    misses: pushed out, back", "b_back", ""), ("    misses: both of these", "b_both", ""), ("    misses: new", "b_new", ""), ("    not mapped", "b_void", ""),
                ("    map changes seen, in 30 s", "b_maps", ""),
                ("    slow binds", "b_slows", ""), ("    vertex, index: miss or new", "b_vis", ""), ("    Buffers made by shaders", "b_made", ""),
                ("    Buffers made by others", "b_made_elsewhere", ""), ("    Buffers dropped elsewhere", "b_gone", ""), ("    KiB of new Buffers", "b_newKiB", ""))
DRAW_SPLIT = (("  up to the descriptors", "d_bind", "%"), ("  state and commands", "d_cmds", "%"), ("  targets again: none before", "d_none", ""), ("  targets again: registers", "d_regs", ""),
              ("  targets again: other slots", "d_slots", ""), ("  targets again: pictures", "d_images", ""), ("  targets again: submission", "d_tick", ""),
              ("  targets again: new frame", "d_gc", ""), ("  targets again: clear waits", "d_clear", ""), ("  targets again: switched off", "d_off", ""),
              ("  color targets missed", "d_missed", ""), ("    of them in the last 8", "d_last8", ""), ("    of them, picture changed", "d_stale", ""))
FORK_SPLIT = (("  today's shares would give", "f_now", "%"), ("  draws handed over", "f_given", "%"), ("    kept", "f_kept", "%"), ("    thrown away with the hand-over", "f_dropped", "%"),
              ("    left by a worker", "f_stopped", "%"), ("  done by workers for nothing", "f_redone", "%"))
ROWS = (("first= (a first stage could take)", "first", "%"), ("wait= (all waits)", "wait", "%"), ("  of it: waiting for uploads", "upload", "%"),
        ("  of it: the graphics card", "card", "%"), ("  of it: the draw workers", "join", "%"), ("  of it: the frame cap", "cap", "%"),
        ("packets and registers", "regs", "%"), ("tests in front of the look-up", "tests", "%"), ("program look-up", "find", "%"),
        ("start (stays with the caches)", "start", "%"), ("caches", "cache", "%"), *SPLIT, *BUFFER_SPLIT, ("recording", "record", "%"), *DRAW_SPLIT, ("events", "events", "%"),
        ("handing draws to workers", "fork", "%"), *FORK_SPLIT, ("thread's CPU time", "cpu", "%"), ("work without a core (at least)", "off", "%"),
        ("tables read a frame", "tables", ""), ("stops a frame", "stops", ""), ("  at register tables", "stops_regs", ""),
        ("  at vertex tables", "stops_vertex", ""), ("  at shader tables", "stops_shader", ""), ("hits: bytes in the queue", "hits_queue", ""),
        ("hits: bytes on the card", "hits_card", ""), ("hits: page in the queue", "hits_queue_page", ""), ("hits: page on the card", "hits_card_page", ""),
        ("steps that write by address", "by_address", ""),
        ("draws the workers did", "kept", "%"), ("draws in short runs, flush ends", "flush", "%"), ("draws a frame", "draws", ""),
        ("compute steps a frame", "disp", ""), ("frames a second", "fps", ""))


def missing(pcs):
    """What rule A still needs before it can say yes."""
    full = [p for p in pcs if p["lines"] >= LINES]
    need = [f"{PCS - len(full)} more PC(s) with {LINES} good lines of fights"] if len(full) < PCS else []
    need += [] if any(p["cores"] == 6 for p in full) else ["one with 6 cores"]
    return "missing for rule A: " + ", ".join(need) + "." if need else ""


def report(names, pcs):
    lines = ["%-34s" % "" + "".join("%14s" % n[-13:] for n in names)]
    lines.append("%-34s" % "lines of fights (where/stops/runs)" + "".join("%14s" % f"{p['lines']}/{p['stop_lines']}/{p['run_lines']}" for p in pcs))
    for text, key, unit in ROWS:
        if any((text, key, unit) in rows and not any(p[lines_of] for p in pcs) for rows, lines_of in ((SPLIT, "split_lines"), (BUFFER_SPLIT, "buffer_lines"), (DRAW_SPLIT, "draw_lines"), (FORK_SPLIT, "fork_lines"))):
            continue
        lines.append("%-34s" % text + "".join("%14s" % ("?" if p[key] is None else f"{p[key]:.1f}{unit}") for p in pcs))
    lines.append("")
    table = rules(pcs)
    for rule, text, ok, found in table:
        lines.append("%s  %-52s %-4s %s" % (rule, text, "?" if ok is None else "yes" if ok else "no", found))
    lines.append("")
    lines.append(verdict(table))
    if missing(pcs):
        lines.append(missing(pcs))
    for n, p in zip(names, pcs):
        if p["refused"]:
            lines.append(f"note: {n}: {p['refused']} line(s) refused: the thread had no core for much of its work. Ask for a fight with other programs closed.")
        if p["lines"] < LINES:
            lines.append(f"note: {n} has {p['lines']} good gt-where line(s) of a fight; {LINES} are needed.")
        if p["broken"]:
            lines.append(f"note: {n} has {p['broken']} line(s) that are not whole.")
        if p["cap"] is not None and p["cap"] > 5.0:
            lines.append(f"note: {n} had the frame cap on ({p['cap']:.0f}% of the time went to it). Ask for a fight without it.")
        if p["off"] is not None and p["off"] > 10.0:
            lines.append(f"note: {n}: for {p['off']:.0f}% of the time the thread had work but no core, or stood at a lock.")
        if p["lines"] and p["stop_lines"] and p["stops"] is None:
            lines.append(f"note: {n} has no log of the card's writes (no second queue): what is in the queue is not known.")
    return "\n".join(lines) + "\n"


def main(argv):
    files, fight, cores = [], 2000.0, []
    args = iter(argv)
    for a in args:
        if a == "--fight":
            fight = float(next(args))
        elif a == "--cores":
            cores = [int(c) for c in next(args).split(",")]
        elif a in ("-h", "--help"):
            print(__doc__)
            return 0
        else:
            files.append(a)
    if not files:
        print(__doc__)
        return 2
    pcs = []
    for i, name in enumerate(files):
        text = sys.stdin.read() if name == "-" else open(name, encoding="utf-8", errors="replace").read()
        pc = read(text)
        pc["cores"] = cores[i] if i < len(cores) else pc["cores"]
        pcs.append(sum_up(pc, fight))
    print(report([re.split(r"[\\/]", f)[-1] for f in files], pcs), end="")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
