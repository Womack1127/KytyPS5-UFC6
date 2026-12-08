"""drawdiff.py <crowd REGIMES.xls> <no-crowd REGIMES.xls>: draw labels by share of traced GPU time, crowd minus
no-crowd (shares, so traces of different length compare), scaled to ms at a 22 ms frame."""
import csv, sys
from collections import defaultdict


def load(path, cap=8.0):
    rows = list(csv.reader(open(path, encoding="utf-8", errors="replace", newline=""), delimiter="\t"))
    h = rows[0]
    ci = [i for i, x in enumerate(h) if x.endswith("gpc__cycles_elapsed.avg")][2]
    hi = [i for i, x in enumerate(h) if x.endswith("gpc__cycles_elapsed.avg.per_second")][2]
    d, n, tot = defaultdict(float), defaultdict(int), 0.0
    for r in rows[1:]:
        try:
            ms = float(r[ci]) / float(r[hi]) / 1e6
        except (ValueError, IndexError, ZeroDivisionError):
            continue
        if ms != ms or ms > cap:
            continue
        tot += ms
        d[r[0]] += ms
        n[r[0]] += 1
    return {k: v / tot for k, v in d.items()}, n


a, an = load(sys.argv[1])
b, bn = load(sys.argv[2])
frame = 22.0
diff = sorted(((a.get(k, 0) - b.get(k, 0), k) for k in set(a) | set(b) if k.startswith("draw")), reverse=True)
print(f"draw share: crowd {100*sum(v for k, v in a.items() if k.startswith('draw')):.1f}%  "
      f"no crowd {100*sum(v for k, v in b.items() if k.startswith('draw')):.1f}%")
print("draws grown most with the crowd (ms per 22 ms frame: crowd / no crowd, regimes crowd / no crowd)")
for d, k in diff[:15]:
    print(f"  {k:20} {frame*a.get(k,0):6.3f} / {frame*b.get(k,0):6.3f}   {an.get(k,0):5d} / {bn.get(k,0):5d}")
print("new draw labels only with the crowd:", sum(1 for k in a if k.startswith("draw") and k not in b),
      f"= {frame*sum(v for k, v in a.items() if k.startswith('draw') and k not in b):.2f} ms/frame")
