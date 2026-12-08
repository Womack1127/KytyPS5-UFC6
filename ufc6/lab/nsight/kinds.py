"""kinds.py <GPUTRACE_REGIMES.xls> [max_ms=8]: GPU ms by label kind (draw/dispatch/barrier), rows longer than max_ms
(spans over the capture, not one command) left out; plus the top draws."""
import csv, sys
from collections import defaultdict
rows = list(csv.reader(open(sys.argv[1], encoding="utf-8", errors="replace", newline=""), delimiter="\t"))
cap = float(sys.argv[2]) if len(sys.argv) > 2 else 8.0
h = rows[0]
ci = [i for i, x in enumerate(h) if x.endswith("gpc__cycles_elapsed.avg")][2]
hi = [i for i, x in enumerate(h) if x.endswith("gpc__cycles_elapsed.avg.per_second")][2]
kind, draws, dropped = defaultdict(float), defaultdict(lambda: [0.0, 0]), 0.0
for r in rows[1:]:
    try:
        ms = float(r[ci]) / float(r[hi]) / 1e6
    except (ValueError, IndexError, ZeroDivisionError):
        continue
    if ms != ms:
        continue
    if ms > cap:
        dropped += ms
        continue
    k = r[0].split(" ")[0]
    kind[k] += ms
    if k == "draw":
        draws[r[0]][0] += ms
        draws[r[0]][1] += 1
print(f"dropped spans > {cap} ms: {dropped:.1f} ms")
for k, v in sorted(kind.items(), key=lambda x: -x[1]):
    print(f"  {k:10} {v:8.2f} ms")
print(f"  total      {sum(kind.values()):8.2f} ms")
print("top draws (ms, regimes):")
for n, (ms, c) in sorted(draws.items(), key=lambda x: -x[1][0])[:15]:
    print(f"  {n:20} {ms:7.3f} {c:5d}")
print(f"distinct draw labels: {len(draws)}, draw regimes: {sum(c for _, c in draws.values())}")
