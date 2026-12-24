# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

"""Paired smoothness of a Play-perf A/B log: each ON phase against the OFF phases beside it.
  python ab-smooth.py <log>
Prints in how many pairs ON had fewer frames over 20 ms and less frame-to-frame jitter, with medians.
Same phase rules as ab-summary.ps1 (first second of a phase left out, frames over 250 ms dropped,
phases over 90 fps = menus left out)."""
import statistics as S
import sys

phases, cur, last = [], None, 0
for line in open(sys.argv[1], errors="ignore"):
    if not line.startswith("ab frame "):
        continue
    p = line.split()
    t, s = int(p[2]), int(p[3])
    if cur is None or cur[0] != s:
        cur = [s, t, []]
        phases.append(cur)
    elif (t - cur[1]) / 1e9 >= 1:
        ms = (t - last) / 1e6
        if ms <= 250:
            cur[2].append(ms)
    last = t


def stats(x):
    return (1000 * len(x) / sum(x), 100 * sum(v > 20 for v in x) / len(x),
            S.mean(abs(x[i] - x[i - 1]) for i in range(1, len(x))))


st = [stats(p[2]) if len(p[2]) >= 30 else None for p in phases]
slow, jitter = [], []
for i, p in enumerate(phases):
    if p[0] != 1 or not st[i] or st[i][0] > 90:
        continue
    near = [st[j] for j in (i - 1, i + 1) if 0 <= j < len(phases) and st[j] and st[j][0] <= 90]
    if near:
        slow.append(st[i][1] - S.mean(n[1] for n in near))
        jitter.append(st[i][2] - S.mean(n[2] for n in near))
if slow:
    print(f"pairs {len(slow)} | frames over 20 ms: ON better in {sum(d < 0 for d in slow)}, median {S.median(slow):+.1f} points"
          f" | jitter: ON better in {sum(d < 0 for d in jitter)}, median {S.median(jitter):+.2f} ms")
