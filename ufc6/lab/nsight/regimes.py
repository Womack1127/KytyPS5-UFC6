"""regimes.py <GPUTRACE_REGIMES.xls> [frame 0..2]: per-label GPU time and where SM-idle / wait-for-idle time goes."""
import csv, sys
from collections import defaultdict

path = sys.argv[1]
frame = int(sys.argv[2]) if len(sys.argv) > 2 else 2
rows = list(csv.reader(open(path, encoding="utf-8", errors="replace", newline=""), delimiter="\t"))
head = rows[0]


def col(name):
    idx = [i for i, h in enumerate(head) if h.endswith(name)]
    assert len(idx) >= 3, (name, idx)
    return idx[frame]


C = {k: col(v) for k, v in {
    "cyc": "gpc__cycles_elapsed.avg", "hz": "gpc__cycles_elapsed.avg.per_second",
    "idle": "tpc__warps_inactive_sm_idle_realtime.avg.pct_of_peak_sustained_elapsed",
    "unused": "tpc__warps_inactive_sm_active_realtime.avg.pct_of_peak_sustained_elapsed",
    "cs": "tpc__warps_active_shader_cs_realtime.avg.pct_of_peak_sustained_elapsed",
    "ps": "tpc__warps_active_shader_ps_realtime.avg.pct_of_peak_sustained_elapsed",
    "wfi": "fe__cycles_stalled_cmd_wfi_queue_sync.avg.pct_of_peak_sustained_elapsed",
    "goidle": "fe__output_ops_cmd_go_idle_queue_sync.sum",
    "sm": "sm__throughput.avg.pct_of_peak_sustained_elapsed",
    "l1": "l1tex__throughput.avg.pct_of_peak_sustained_elapsed",
    "dram": "dramc__throughput.avg.pct_of_peak_sustained_elapsed",
    "ctas": "tpc__ctas_active_queue_sync_realtime.avg.pct_of_peak_sustained_elapsed",
    "regs": "tpc__sm_rf_registers_allocated_shader_cs_queue_sync_realtime.avg.pct_of_peak_sustained_elapsed",
}.items()}


def f(r, k):
    try:
        v = float(r[C[k]])
    except (ValueError, IndexError):
        return None
    return None if v != v else v  # the export has "nan" cells


agg = defaultdict(lambda: defaultdict(float))
total = defaultdict(float)
for r in rows[1:]:
    cyc, hz = f(r, "cyc"), f(r, "hz")
    if not cyc or not hz:
        continue
    ms = cyc / hz / 1e6  # hz column is in GHz
    name = r[0]
    # Group by label kind + hash ("dispatch 0df40019", "barrier image upload", ...).
    a = agg[name]
    a["ms"] += ms
    a["n"] += 1
    for k in ("idle", "unused", "cs", "ps", "wfi", "sm", "l1", "dram", "ctas", "regs"):
        v = f(r, k)
        if v is not None:
            a[k] += v * ms  # time-weighted
    a["goidle"] += f(r, "goidle") or 0
    total["ms"] += ms
    total["idle_ms"] += (f(r, "idle") or 0) / 100 * ms
    total["wfi_ms"] += (f(r, "wfi") or 0) / 100 * ms
    total["goidle"] += f(r, "goidle") or 0

print(f"all traced frames (3 columns are equal, rows span frames): {total['ms']:.2f} ms in {sum(a['n'] for a in agg.values()):.0f} regimes, "
      f"SM-idle {total['idle_ms']:.2f} ms ({100*total['idle_ms']/total['ms']:.1f}%), "
      f"front-end wait-for-idle {total['wfi_ms']:.2f} ms, go-idle ops {total['goidle']:.0f}")


def line(name, a):
    w = lambda k: a[k] / a["ms"] if a["ms"] else 0
    return (f"  {name[:34]:34} {a['ms']:7.3f} {a['n']:5.0f}  idle {w('idle'):5.1f}% "
            f"idle_ms {w('idle')*a['ms']/100:6.3f}  wfi {w('wfi'):5.1f}%  goidle {a['goidle']:4.0f}  "
            f"SM {w('sm'):5.1f} cs {w('cs'):5.1f} ps {w('ps'):5.1f} unused {w('unused'):5.1f} "
            f"ctas {w('ctas'):5.1f} regs {w('regs'):5.1f} L1 {w('l1'):5.1f} dram {w('dram'):5.1f}")


print("\n== top labels by GPU time")
for name, a in sorted(agg.items(), key=lambda x: -x[1]["ms"])[:30]:
    print(line(name, a))
print("\n== top labels by SM-idle time (time x fraction of SMs with nothing to run)")
for name, a in sorted(agg.items(), key=lambda x: -x[1]["idle"] / 100)[:25]:
    print(line(name, a))
print("\n== by kind")
kinds = defaultdict(lambda: defaultdict(float))
for name, a in agg.items():
    k = name.split(" ")[0] if not name.startswith("barrier") else name
    if name.startswith("barrier"):
        k = "barrier (all)"
    for key, v in a.items():
        kinds[k][key] += v
for name, a in sorted(kinds.items(), key=lambda x: -x[1]["ms"]):
    print(line(name, a))
