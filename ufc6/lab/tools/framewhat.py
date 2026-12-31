#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""framewhat.py - what is a frame of the game made of? Reads the "gt-frame" lines (test version 8 and later) out of logs or pasted reports.

  python3 framewhat.py <log or report> [<another PC's> ...] [--fight N] [--top N]

Each file is one PC. A log has one whole frame for each 30 seconds, a report the one of its heaviest 30 seconds. Only frames with at least N draws count
(default 1000: no menu), and a PC's numbers are the mean of its frames. "-": standard input. Lines are data: nothing in them is run, and a frame with a line that
is not whole, or whose numbers contradict each other, is left out and counted. A report that was too large for the form lost the end of its measurements:
a frame whose last lines are missing counts with those that are there. The same frame twice (a report and its log) counts once.

Kinds of draw are rules of the engine, not the game's names: shadow = no color target and square, depth = no color target, any other, screen = 3 or 4 vertices, scene =
with a depth test, flat and ui = without one, in front of and behind the last scene draw, none = no target. "maps" are different targets (in an atlas:
places in it; a target that is cleared and used again counts again, one that is used again without a clear does not: at least so many), "passes" draws in a row to the
same one, for shadow and depth without a compute step between them. All fields: src/graphics/host_gpu/renderer/frameCensus.h.

A line only has room for the largest sizes and shaders. What had none is "not named". A shader that is named in some frames only counts as 0 in the others, so its
mean can be too low. Shaders have the first 7 of the 16 digits of their number (files of dumped shaders start with them). Names in brackets are what the lab's notes
(ufc6/lab/HANDOFF.md) say about a number; the game's code can change with an update, and then they are gone.
"""

import re
import sys

KINDS = ("shadow", "depth", "scene", "screen", "flat", "ui", "none")
HEAD = ("draws", "steps", "passes", "indices", "indirect", "instanced", "vertex", "pipes", "targets")
TWO = ("draws", "steps", "instanced")
SIZE = r"\d+x\d+(?:x\d)?(?::\d+x\d+)?"
HASH = r"(?:[0-9a-f]{7}|<\.\.\.>)"  # <...>: the report took it for a word (1 of 900 numbers has no digit in it).
NUMBER = r"(\d+k?)"  # 10k: rounded to thousands.
# The first half of a shader's number: what the notes say it is.
KNOWN = {k[:7]: v for k, v in {"52b4cf2e": "crowd", "7ea71c7b": "crowd", "2ecbace3": "crowd, with motion", "4786e2d1": "crowd", "806d8cdf": "crowd", "0aabe032": "motion vectors",
         "2398a94b": "body skin", "72122c80": "head skin", "0df40019": "shadow filter", "2ef93a49": "hair", "11699e14": "cloth", "37eda09a": "temporal anti-aliasing",
         "5a05e4de": "16x16 tiles, largest and smallest", "de7aec62": "sorting"}.items()}


def value(text):
    return int(text[:-1]) * 1000 if text.endswith("k") else int(text)


def numbers(word, name, count):
    m = re.fullmatch(r"%s=%s" % (re.escape(name), "/".join([NUMBER] * count)), word)
    return tuple(value(x) for x in m.groups()) if m else None


def head(text):
    """The first line's fields as {name: number or numbers}, or None: not whole, or something else in it."""
    words = text.split()
    bars = [i for i, w in enumerate(words) if w == "|"]
    if not 1 <= len(bars) <= 2 or bars[0] != len(HEAD) or bars[-1] != len(words) - 2:
        return None
    out = {k: (0, 0, 0, 0) for k in KINDS}
    kinds = words[bars[0] + 1:bars[1]] if len(bars) == 2 else []
    order = [k for k in KINDS if any(w.startswith(k + "=") for w in kinds)]
    if len(order) != len(kinds):
        return None
    for word, name, count in [(w, n, 2 if n in TWO else 1) for w, n in zip(words, HEAD)] + [(w, k, 4) for w, k in zip(kinds, order)] + [(words[-1], "crowd", 3)]:
        got = numbers(word, name, count)
        if got is None:
            return None
        out[name] = got if count > 1 else got[0]
    return out


def tail(word):
    """rest=a/b: entries without room, and their draws or steps."""
    return numbers(word, "rest", 2)


def passes(text):
    """{(kind, size): (maps, passes, draws)} and {kind: (sizes, draws) without room}, or None."""
    sizes, rest = {}, {}
    for part in text.split(" | "):
        kind, *words = part.split() or [""]
        if kind not in KINDS or kind in rest or not words:
            return None
        rest[kind] = (0, 0)
        for i, word in enumerate(words):
            m = re.fullmatch(r"(%s)=(\d+)/(\d+)/(\d+)" % SIZE, word)
            if m:
                sizes[kind, m[1]] = tuple(int(x) for x in m.groups()[1:])
            elif i + 1 == len(words) and tail(word):
                rest[kind] = tail(word)
            else:
                return None
    return sizes, rest


def named(text, start, entry, numbers):
    """A line "kinds=n ... | entry=numbers ... rest=a/b": the numbers in front, [(entry, numbers)], and the rest. None: not whole."""
    m = re.fullmatch(start + r" \|((?: \S+)*)", text)
    if not m:
        return None
    rows, rest = [], (0, 0)
    words = m[m.lastindex].split()
    for i, word in enumerate(words):
        got = re.fullmatch(r"(%s)=%s" % (entry, numbers), word)
        if got:
            rows.append((got[1], tuple(value(x or got[2]) for x in got.groups()[1:])))  # (No copies: as many as draws.)
        elif i + 1 == len(words) and tail(word):
            rest = tail(word)
        else:
            return None
    return [value(x) for x in m.groups()[:-1]], rows, rest


LINES = ("gt-frame", "gt-frame-passes", "gt-frame-shaders", "gt-frame-steps")


def impossible(f):
    """What cannot be in a frame, or None. The numbers are right or wrong one by one: a single damaged digit is only seen where another number knows better."""
    h = f["head"]
    draws, steps = h["draws"][0], h["steps"][0]
    kinds = [h[k] for k in KINDS]
    for what, wrong in (
            ("crowd= has more draws than the frame, or than the shadow maps", h["crowd"][0] > draws or h["crowd"][2] > min(h["crowd"][0], h["shadow"][2])),
            ("more draws with copies, or from the card, than draws", max(h["instanced"][0], h["indirect"]) > draws),
            ("more pipelines than draws", h["pipes"] > draws),
            ("more maps than passes, or more passes than draws", any(not m <= p <= d for m, p, d, _ in kinds) or any(not m <= p <= d for m, p, d in f["sizes"].values())),
            ("passes= does not go with the passes of the kinds", not max(k[1] for k in kinds) <= h["passes"] <= sum(k[1] for k in kinds)),
            ("the sizes of a kind have more maps or passes than the kind", any(sum(v[i] for (k, _), v in f["sizes"].items() if k == kind) > h[kind][i] for kind in KINDS for i in (0, 1))),
            ("kinds= of the shaders is not how many there are", "shaders" in f["has"] and f["shader-kinds"] != len(f["shaders"]) + f["shader-rest"][0]),
            ("shaders of a kind have more draws than the kind", any(sum(n[0] for s, n in f["shaders"] if s.startswith(k + "-")) > h[k][2] for k in KINDS)),
            ("kinds= of the steps is not how many there are", "steps" in f["has"] and f["step-kinds"] != len(f["steps"]) + f["step-rest"][0]),
            ("more steps counted by the card than steps", any(n[1] > n[0] for _, n in f["steps"]) or sum(n[0] for _, n in f["steps"]) > steps)):
        if wrong:
            return what
    return None


def frame(lines):
    """One frame of its lines {name: text}, or None: a line is broken or missing in the middle, or the lines contradict each other. "has": which of the three behind the first."""
    want = [n for n in LINES[1:] if n in lines]
    first = head(lines["gt-frame"])
    if first is None or first["draws"][0] != first["draws"][1] or first["steps"][0] != first["steps"][1] or sum(first[k][2] for k in KINDS) != first["draws"][0]:
        return None
    whole = [n for n in LINES[1:] if first["steps" if n == "gt-frame-steps" else "draws"][0]]
    if want != whole[:len(want)]:
        return None  # (Cut off is only the end.)
    out = {"has": [n[9:] for n in want], "cut": want != whole, "head": first, "sizes": {}, "size-rest": {}, "shaders": [], "shader-kinds": 0, "shader-rest": (0, 0), "steps": [], "step-kinds": 0, "groups": 0, "step-rest": (0, 0)}
    if "passes" in out["has"]:
        sizes = passes(lines["gt-frame-passes"])
        if not sizes:
            return None
        out["sizes"], out["size-rest"] = sizes
        for kind in KINDS:
            if sum(v[2] for (k, _), v in out["sizes"].items() if k == kind) + out["size-rest"].get(kind, (0, 0))[1] != first[kind][2]:
                return None
    if "shaders" in out["has"]:
        shaders = named(lines["gt-frame-shaders"], r"kinds=(\d+)", r"(?:%s)-%s(?:-%s)?" % ("|".join(KINDS), HASH, HASH), r"(\d+)(?:/(\d+))?")
        if not shaders:
            return None
        (out["shader-kinds"],), out["shaders"], out["shader-rest"] = shaders
        if sum(n[0] for _, n in out["shaders"]) + out["shader-rest"][1] != first["draws"][0]:
            return None
    if "steps" in out["has"]:
        steps = named(lines["gt-frame-steps"], r"kinds=(\d+) groups=(\d+k?)", HASH, r"(\d+)/(\d+)/" + NUMBER)
        if not steps:
            return None
        (out["step-kinds"], out["groups"]), out["steps"], out["step-rest"] = steps
        if sum(n[0] for _, n in out["steps"]) + out["step-rest"][1] != first["steps"][0]:
            return None
    return out


def read(text):
    """One PC: {"frames": [...], "broken": n, "impossible": [what, ...], "twice": n}. The lines of a frame stand directly behind each other."""
    pc, now, seen = {"frames": [], "broken": 0, "impossible": [], "twice": 0}, None, set()
    block = None  # The draws of a frame of the same 30 seconds, on average: "gt-where:" stands in front.

    def done():
        if now is not None:
            got, same = frame(now), tuple(now.items())
            wrong = impossible(got) if got else None
            if got is None:
                pc["broken"] += 1
            elif wrong:
                pc["impossible"].append(wrong)
            elif same in seen:
                pc["twice"] += 1
            else:
                seen.add(same)
                pc["frames"].append(got | {"block": block})
    for line in text.splitlines():
        m = re.search(r"(?:^|[\s>`])(gt-frame(?:-passes|-shaders|-steps)?): (.*?)\s*`?$", line)
        if not m:
            if line.strip():
                done()
                now = None
                where = re.search(r"(?:^|[\s>`])gt-where: .*\bdraws=(\d+) ", line)
                block = int(where[1]) if where else block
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
    known = [KNOWN[p] for p in number.split("-") if p in KNOWN]
    return f"  ({', '.join(dict.fromkeys(known))})" if known else ""


def table(rows, first):
    """Rows of text; the first column to the left, all others to the right."""
    rows = [first] + rows
    wide = [max(len(r[i]) for r in rows) for i in range(len(first))]
    return ["  " + "  ".join(c.ljust(wide[i]) if i == 0 else c.rjust(wide[i]) for i, c in enumerate(r[:len(first)])).rstrip() + (r[len(first)] if len(r) > len(first) else "") for r in rows]


def report(name, pc, fight, top):
    frames = [f for f in pc["frames"] if f["head"]["draws"][0] >= fight]
    out = [f"{name}: {len(frames)} frame(s) of a fight" + (f", {len(pc['frames']) - len(frames)} with fewer than {fight:.0f} draws" if len(pc["frames"]) > len(frames) else "") +
           (f", {pc['broken']} not whole" if pc["broken"] else "") + (f", {pc['twice']} there twice" if pc["twice"] else "")]
    out += [f"  left out, its numbers cannot be: {what}" for what in pc["impossible"]]
    if not frames:
        return out + ["  no gt-frame: lines of a fight. They come with test version 8." if not pc["frames"] else "  nothing to work with (--fight takes another limit)"]
    n = len(frames)
    known = [f for f in frames if f["block"]]
    if known:
        out.append(f"  the frames of the same 30 seconds have {sum(f['block'] for f in known) / len(known):.0f} draws on average; the ones looked at here have {sum(f['head']['draws'][0] for f in known) / len(known):.0f}")
    cut = sum(f["cut"] for f in frames)
    if cut:
        out.append(f"  {cut} of them without the last lines (the report was cut): the tables below have what is there")
    of = lambda pick: sum(pick(f["head"]) for f in frames) / n
    draws, steps = of(lambda h: h["draws"][0]), of(lambda h: h["steps"][0])
    low, high = min(f["head"]["draws"][0] for f in frames), max(f["head"]["draws"][0] for f in frames)
    out.append(f"  {draws:.0f} draws{f' ({low} to {high})' if n > 1 else ''} in {of(lambda h: h['passes']):.0f} passes, {steps:.0f} compute steps, {of(lambda h: h['indices']) / 1e6:.2f} million indices")
    out.append(f"  different: {of(lambda h: h['pipes']):.0f} pipelines, {of(lambda h: h['targets']):.0f} targets, {of(lambda h: h['vertex']):.0f} vertex buffers; "
               f"{of(lambda h: h['instanced'][0]):.0f} draws have copies, {of(lambda h: h['instanced'][1]):.0f} in all")
    card = of(lambda h: h["indirect"])
    if card:
        out.append(f"  {card:.0f} of these draws get their numbers from the card: each counts as 1 index and 1 copy here, so all numbers of indices, copies and people are too low")
    share = lambda x, whole: f"{100.0 * x / whole:.1f}%" if whole else "-"
    whole = of(lambda h: h["indices"])
    rows = [[k, f"{of(lambda h: h[k][2]):.0f}", share(of(lambda h: h[k][2]), draws), f"{of(lambda h: h[k][1]):.0f}", f"{of(lambda h: h[k][0]):.0f}", share(of(lambda h: h[k][3]), whole)] for k in KINDS]
    out += [""] + table([r for r in rows if r[1] != "0" or r[2] != "0.0%"], ["kind of draw", "draws", "share", "passes", "maps (at least)", "indices"])
    crowd = of(lambda h: h["crowd"][0])
    out.append(f"  crowd, by its known shaders: {crowd:.0f} draws ({share(crowd, draws)}), {of(lambda h: h['crowd'][1]):.0f} people; {of(lambda h: h['crowd'][2]):.0f} of these draws are in shadow maps" if crowd else
               "  crowd: no draw has one of its known shaders (it is off, or an update has changed them)")
    for title, kinds in (("shadow maps, by size (target:map)", KINDS[:1]), ("other passes, by the targets' size (width x height x color targets)", KINDS[1:])):
        some = [f for f in frames if "passes" in f["has"]]
        sizes = mean(some, lambda f: [((k, s), (v[2], v[0], v[1])) for (k, s), v in f["sizes"].items() if k in kinds], 3)
        if sizes:
            shown = sizes if len(kinds) == 1 else sizes[:top]
            left = sum(f["size-rest"].get(k, (0, 0))[1] for f in some for k in kinds) / len(some) + sum(v[0] for _, v in sizes[len(shown):])
            out += [""] + table([[s if len(kinds) == 1 else f"{k} {s}", f"{v[0]:.0f}", share(v[0], draws), f"{v[1]:.0f}", f"{v[2]:.0f}"] for (k, s), v in shown] +
                                ([["not named", f"{left:.0f}", share(left, draws), "", ""]] if left >= 0.5 else []), [title, "draws", "share", "maps", "passes"])
    some = [f for f in frames if "shaders" in f["has"]]
    shaders = mean(some, lambda f: f["shaders"], 2)
    if shaders:
        draws = sum(f["head"]["draws"][0] for f in some) / len(some)
        left = draws - sum(v[0] for _, v in shaders[:top])
        out += [""] + table([[s, f"{v[0]:.0f}", share(v[0], draws), f"{v[1]:.0f}", note(s)] for s, v in shaders[:top]] + ([["not named", f"{left:.0f}", share(left, draws), "", ""]] if left >= 0.5 else []),
                            [f"shaders: kind-vertex-pixel ({sum(f['shader-kinds'] for f in some) / len(some):.0f} different)", "draws", "share", "copies"])
    some = [f for f in frames if "steps" in f["has"] or not f["head"]["steps"][0]]
    kinds = mean(some, lambda f: f["steps"], 3)
    if kinds:
        steps = sum(f["head"]["steps"][0] for f in some) / len(some)
        left = steps - sum(v[0] for _, v in kinds[:top])
        out += [""] + table([[s, f"{v[0]:.0f}", share(v[0], steps), f"{v[2]:.0f}" if v[0] > v[1] else "?", f"{v[1]:.0f}", note(s)] for s, v in kinds[:top]] +
                            ([["not named", f"{left:.0f}", share(left, steps), "", "", ""]] if left >= 0.5 else []),
                            [f"compute steps, by shader ({sum(f['step-kinds'] for f in some) / len(some):.0f} different)", "steps", "share", "groups", "counted by the card"])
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
