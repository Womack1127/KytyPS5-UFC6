#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""framewhat.py - what is a frame of the game made of? Reads the "gt-frame" lines (test version 8 and later) out of logs or pasted reports.

  python3 framewhat.py <log or report> [<another PC's> ...] [--fight N] [--top N]

Each file is one PC. A log has one whole frame for each 30 seconds, a report the one of its heaviest 30 seconds. Only frames with at least N draws count
(default 1000: no menu), and a PC's numbers are the mean of its frames. "-": standard input. Lines are data: nothing in them is run, and a line that
is not whole, or whose numbers contradict each other, is left out and counted.

Kinds of draw are rules of the engine, not the game's names: shadow = no color target and square, depth = no color target, any other, screen = 3 or 4 vertices, scene =
with a depth test, flat and ui = without one, in front of and behind the last scene draw, none = no target. "maps" are different targets (in an atlas:
places in it), "passes" draws in a row to the same one. All fields: src/graphics/host_gpu/renderer/frameCensus.h.

A line only has room for the largest sizes and shaders. What had none is "not named". A shader that is named in some frames only counts as 0 in the others, so its
mean can be too low. "<id>": the report's check for private things took the number out (about 1 of 400 numbers looks like text). Names in brackets are what the
lab's notes (ufc6/lab/HANDOFF.md) say about a number; the game's code can change with an update, and then they are gone.
"""

import re
import sys

KINDS = ("shadow", "depth", "scene", "screen", "flat", "ui", "none")
HEAD = ("draws", "steps", "passes", "indices", "instanced", "indirect", "vertex", "index", "pipes", "targets", "rings", "lost")
TWO = ("draws", "steps", "instanced", "crowd")
SIZE = r"\d+x\d+(?:x\d)?(?::\d+x\d+)?"
HASH = r"(?:[0-9a-f]{16}|<id>)"
# The first half of a shader's number: what the notes say it is.
KNOWN = {"52b4cf2e": "crowd", "7ea71c7b": "crowd", "2ecbace3": "crowd, with motion", "4786e2d1": "crowd", "806d8cdf": "crowd", "0aabe032": "motion vectors",
         "2398a94b": "body skin", "72122c80": "head skin", "0df40019": "shadow filter", "2ef93a49": "hair", "11699e14": "cloth", "37eda09a": "temporal anti-aliasing",
         "5a05e4de": "16x16 tiles, largest and smallest", "de7aec62": "sorting"}


def numbers(word, name, count):
    m = re.fullmatch(r"%s=%s" % (re.escape(name), "/".join([r"(\d+)"] * count)), word)
    return tuple(int(x) for x in m.groups()) if m else None


def head(text):
    """The first line's fields as {name: number or numbers}, or None: not whole, or something else in it."""
    words, out = text.split(), {}
    names = [(n, 2 if n in TWO else 1) for n in HEAD] + ["|"] + [(k, 4) for k in KINDS] + ["|", ("crowd", 2), ("crowd-shadow", 1)]
    if len(words) != len(names):
        return None
    for word, what in zip(words, names):
        if what == "|":
            if word != "|":
                return None
            continue
        got = numbers(word, *what)
        if got is None:
            return None
        out[what[0]] = got if len(got) > 1 else got[0]
    return out


def tail(word):
    """rest=a/b: entries without room, and their draws or steps."""
    return numbers(word, "rest", 2)


def passes(text):
    """{(kind, size): (maps, passes, draws, indices)} and {kind: (sizes, draws) without room}, or None."""
    sizes, rest = {}, {}
    for part in text.split(" | "):
        kind, *words = part.split() or [""]
        if kind not in KINDS or kind in rest or not words:
            return None
        rest[kind] = (0, 0)
        for i, word in enumerate(words):
            m = re.fullmatch(r"(%s)=(\d+)/(\d+)/(\d+)/(\d+)" % SIZE, word)
            if m:
                sizes[kind, m[1]] = tuple(int(x) for x in m.groups()[1:])
            elif i and i + 1 == len(words) and tail(word):
                rest[kind] = tail(word)
            else:
                return None
    return sizes, rest


def named(text, start, entry, count):
    """A line "kinds=n ... | entry=numbers ... rest=a/b": the numbers in front, [(entry, numbers)], and the rest. None: not whole."""
    m = re.fullmatch(start + r" \|((?: \S+)*)", text)
    if not m:
        return None
    rows, rest = [], (0, 0)
    words = m[m.lastindex].split()
    for i, word in enumerate(words):
        got = re.fullmatch(r"(%s)=%s" % (entry, "/".join([r"(\d+)"] * count)), word)
        if got:
            rows.append((got[1], tuple(int(x) for x in got.groups()[-count:])))
        elif i + 1 == len(words) and tail(word):
            rest = tail(word)
        else:
            return None
    return [int(x) for x in m.groups()[:-1]], rows, rest


def frame(lines):
    """One frame of its lines {name: text}, or None: a line is missing or broken, or the lines contradict each other."""
    first = head(lines["gt-frame"])
    if first is None or first["lost"] or first["draws"][0] != first["draws"][1] or first["steps"][0] != first["steps"][1] or sum(first[k][2] for k in KINDS) != first["draws"][0]:
        return None
    out = {"head": first, "sizes": {}, "size-rest": {}, "shaders": [], "shader-kinds": 0, "shader-rest": (0, 0), "steps": [], "step-kinds": 0, "groups": 0, "step-rest": (0, 0)}
    if first["draws"][0]:
        sizes = passes(lines.get("gt-frame-passes", ""))
        shaders = named(lines.get("gt-frame-shaders", ""), r"kinds=(\d+)", r"(?:%s)-%s(?:-%s)?" % ("|".join(KINDS), HASH, HASH), 2)
        if not sizes or not shaders:
            return None
        out["sizes"], out["size-rest"] = sizes
        (out["shader-kinds"],), out["shaders"], out["shader-rest"] = shaders
        for kind in KINDS:
            if sum(v[2] for (k, _), v in out["sizes"].items() if k == kind) + out["size-rest"].get(kind, (0, 0))[1] != first[kind][2]:
                return None
        if sum(n[0] for _, n in out["shaders"]) + out["shader-rest"][1] != first["draws"][0]:
            return None
    if first["steps"][0]:
        steps = named(lines.get("gt-frame-steps", ""), r"kinds=(\d+) groups=(\d+)", HASH, 3)
        if not steps:
            return None
        (out["step-kinds"], out["groups"]), out["steps"], out["step-rest"] = steps
        if sum(n[0] for _, n in out["steps"]) + out["step-rest"][1] != first["steps"][0]:
            return None
    return out


def read(text):
    """One PC: {"frames": [...], "broken": n}. The lines of a frame stand directly behind each other."""
    pc, now = {"frames": [], "broken": 0}, None

    def done():
        if now is not None:
            got = frame(now)
            pc["broken"] += got is None
            if got:
                pc["frames"].append(got)
    for line in text.splitlines():
        m = re.search(r"(?:^|[\s>`])(gt-frame(?:-passes|-shaders|-steps)?): (.*?)\s*`?$", line)
        if not m:
            if line.strip():
                done()
                now = None
        elif m[1] == "gt-frame":
            done()
            now = {"gt-frame": m[2]}
        elif now is None or m[1] in now:
            pc["broken"] += 1
        else:
            now[m[1]] = m[2]
    done()
    return pc


def mean(frames, pick, count):
    """The mean of what `pick` finds in each frame ({key: numbers}); a key that a frame does not name is 0 there."""
    total = {}
    for f in frames:
        for key, n in pick(f):
            old = total.setdefault(key, [0.0] * count)
            for i in range(count):
                old[i] += n[i] / len(frames)
    return sorted(total.items(), key=lambda x: (-x[1][0], x[0]))


def note(number):
    known = [KNOWN[p[:8]] for p in number.split("-") if p[:8] in KNOWN]
    return f"  ({', '.join(dict.fromkeys(known))})" if known else ""


def table(rows, first):
    """Rows of text; the first column to the left, all others to the right."""
    rows = [first] + rows
    wide = [max(len(r[i]) for r in rows) for i in range(len(first))]
    return ["  " + "  ".join(c.ljust(wide[i]) if i == 0 else c.rjust(wide[i]) for i, c in enumerate(r[:len(first)])).rstrip() + (r[len(first)] if len(r) > len(first) else "") for r in rows]


def report(name, pc, fight, top):
    frames = [f for f in pc["frames"] if f["head"]["draws"][0] >= fight]
    out = [f"{name}: {len(frames)} frame(s) of a fight" + (f", {len(pc['frames']) - len(frames)} with fewer than {fight:.0f} draws" if len(pc["frames"]) > len(frames) else "") +
           (f", {pc['broken']} not whole" if pc["broken"] else "")]
    if not frames:
        return out + ["  no gt-frame: lines of a fight. They come with test version 8." if not pc["frames"] else "  nothing to work with (--fight takes another limit)"]
    n = len(frames)
    of = lambda pick: sum(pick(f["head"]) for f in frames) / n
    draws, steps = of(lambda h: h["draws"][0]), of(lambda h: h["steps"][0])
    low, high = min(f["head"]["draws"][0] for f in frames), max(f["head"]["draws"][0] for f in frames)
    out.append(f"  {draws:.0f} draws{f' ({low} to {high})' if n > 1 else ''} in {of(lambda h: h['passes']):.0f} passes, {steps:.0f} compute steps, {of(lambda h: h['indices']) / 1e6:.2f} million indices")
    out.append(f"  different: {of(lambda h: h['pipes']):.0f} pipelines, {of(lambda h: h['targets']):.0f} targets, {of(lambda h: h['vertex']):.0f} vertex buffers, {of(lambda h: h['index']):.0f} index buffers; "
               f"{of(lambda h: h['instanced'][0]):.0f} draws have copies, {of(lambda h: h['instanced'][1]):.0f} in all")
    share = lambda x, whole: f"{100.0 * x / whole:.1f}%" if whole else "-"
    whole = of(lambda h: h["indices"])
    rows = [[k, f"{of(lambda h: h[k][2]):.0f}", share(of(lambda h: h[k][2]), draws), f"{of(lambda h: h[k][1]):.0f}", f"{of(lambda h: h[k][0]):.0f}", share(of(lambda h: h[k][3]), whole)] for k in KINDS]
    out += [""] + table([r for r in rows if r[1] != "0" or r[2] != "0.0%"], ["kind of draw", "draws", "share", "passes", "maps", "indices"])
    crowd = of(lambda h: h["crowd"][0])
    out.append(f"  crowd, by its known shaders: {crowd:.0f} draws ({share(crowd, draws)}), {of(lambda h: h['crowd'][1]):.0f} people; {of(lambda h: h['crowd-shadow']):.0f} of these draws are in shadow maps" if crowd else
               "  crowd: no draw has one of its known shaders (it is off, or an update has changed them)")
    for title, kinds in (("shadow maps, by size (target:map)", KINDS[:1]), ("other passes, by the targets' size (width x height x color targets)", KINDS[1:])):
        sizes = mean(frames, lambda f: [((k, s), (v[2], v[0], v[1])) for (k, s), v in f["sizes"].items() if k in kinds], 3)
        if sizes:
            shown = sizes if len(kinds) == 1 else sizes[:top]
            left = sum(f["size-rest"].get(k, (0, 0))[1] for f in frames for k in kinds) / n + sum(v[0] for _, v in sizes[len(shown):])
            out += [""] + table([[s if len(kinds) == 1 else f"{k} {s}", f"{v[0]:.0f}", share(v[0], draws), f"{v[1]:.0f}", f"{v[2]:.0f}"] for (k, s), v in shown] +
                                ([["not named", f"{left:.0f}", share(left, draws), "", ""]] if left >= 0.5 else []), [title, "draws", "share", "maps", "passes"])
    shaders = mean(frames, lambda f: f["shaders"], 2)
    if shaders:
        left = draws - sum(v[0] for _, v in shaders[:top])
        out += [""] + table([[s, f"{v[0]:.0f}", share(v[0], draws), f"{v[1]:.0f}", note(s)] for s, v in shaders[:top]] + ([["not named", f"{left:.0f}", share(left, draws), "", ""]] if left >= 0.5 else []),
                            [f"shaders: kind-vertex-pixel ({sum(f['shader-kinds'] for f in frames) / n:.0f} different)", "draws", "share", "copies"])
    kinds = mean(frames, lambda f: f["steps"], 3)
    if kinds:
        left = steps - sum(v[0] for _, v in kinds[:top])
        out += [""] + table([[s, f"{v[0]:.0f}", share(v[0], steps), f"{v[2]:.0f}" if v[0] > v[1] else "?", f"{v[1]:.0f}", note(s)] for s, v in kinds[:top]] +
                            ([["not named", f"{left:.0f}", share(left, steps), "", "", ""]] if left >= 0.5 else []),
                            [f"compute steps, by shader ({sum(f['step-kinds'] for f in frames) / n:.0f} different)", "steps", "share", "groups", "counted by the card"])
        out.append(f"  {of(lambda h: h['rings']):.0f} steps come from the game's queues beside the graphics")
    return out


def main(argv):
    files, fight, top = [], 1000.0, 20
    args = iter(argv)
    for a in args:
        if a == "--fight":
            fight = float(next(args))
        elif a == "--top":
            top = int(next(args))
        elif a in ("-h", "--help"):
            print(__doc__)
            return 0
        else:
            files.append(a)
    if not files:
        print(__doc__)
        return 2
    out = []
    for n in files:
        text = sys.stdin.read() if n == "-" else open(n, encoding="utf-8", errors="replace").read()
        out += report(re.split(r"[/\\]", n)[-1] if n != "-" else "input", read(text), fight, top) + [""]
    sys.stdout.write("\n".join(out[:-1]) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
