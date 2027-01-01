# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

r"""Text report of an Nsight Graphics GPU Trace export (ngfx --auto-export), so the trace can be read
without the Nsight window.

  python nsight_report.py <export dir>       (the folder holding BASE\, e.g. run\_Nsight\<stamp>)

Prints the frame summary (GPUTRACE_FRAME.xls) and, when the engine labelled its work
(KYTY_NSIGHT_LABELS=1: one label per shader change, "dispatch <hash>", "draw <hash>", ...),
the labels ranked by GPU time (D3DPERF_EVENTS.xls) with their unit metrics (GPUTRACE_REGIMES.xls).
Every value column in the export is one traced frame.
"""
import csv
import os
import sys
from collections import defaultdict


def rows(path):
    if not os.path.exists(path):
        return []
    with open(path, encoding="utf-8", errors="replace", newline="") as f:
        return list(csv.reader(f, delimiter="\t"))


def num(text):
    try:
        return float(text)
    except ValueError:
        return None


# Frame metrics worth reading first, with a short name.
FRAME = [
    ("gpu__engine_cycles_active_gr_or_ce", "GPU busy %"),
    ("sm__throughput.avg", "SM throughput %"),
    ("tpc__warps_inactive_sm_idle", "SMs fully idle %"),
    ("tpc__warps_inactive_sm_active", "SM active, unused warp slots %"),
    ("tpc__warps_active_shader_cs", "compute warps %"),
    ("tpc__warps_active_shader_ps", "pixel warps %"),
    ("tpc__warps_active_shader_vtg", "vertex warps %"),
    ("fe__cycles_stalled_cmd_wfi_queue_sync", "front end waiting for idle %"),
    ("fe__output_ops_cmd_go_idle_queue_sync", "wait-for-idle ops"),
    ("fe__draw_count", "draws"),
    ("gr__dispatch_count", "dispatches"),
    ("l1tex__throughput", "L1/tex throughput %"),
    ("l1tex__t_sector_hit_rate", "L1 hit rate %"),
    ("lts__average_t_sector_hit_rate_realtime", "L2 hit rate %"),
    ("dramc__throughput", "VRAM throughput %"),
    ("sm__inst_executed_pipe_alu_realtime.sum", "ALU (int/logic) instructions"),
    ("smsp__inst_executed_pipe_fma.sum", "FMA (float) instructions"),
    ("sm__inst_executed_realtime.sum", "all instructions"),
]

# Per-label metrics (substring of the column name, short name).
LABEL = [
    ("sm__throughput.avg", "SM%"),
    ("tpc__warps_active_shader_cs", "cs warps%"),
    ("tpc__warps_active_shader_ps", "ps warps%"),
    ("tpc__warps_inactive_sm_idle", "SM idle%"),
    ("l1tex__throughput", "L1%"),
    ("dramc__throughput", "VRAM%"),
    ("fe__output_ops_cmd_go_idle_queue_sync", "go-idle"),
]


def frame_summary(base):
    data = rows(os.path.join(base, "GPUTRACE_FRAME.xls"))
    times = rows(os.path.join(base, "FRAME.xls"))
    print("== frames (one column per traced frame; clocks are locked to base during a trace)")
    for r in times:
        print(f"  {r[0]:<34} " + "  ".join(f"{v:>10}" for v in r[1:]))
    for key, name in FRAME:
        for r in data:
            if key in r[0]:
                vals = [num(v) for v in r[1:]]
                print(f"  {name:<34} " + "  ".join(f"{v:>10.4g}" if v is not None else f"{'-':>10}"
                                                   for v in vals))
                break


def label_table(base, top):
    events = rows(os.path.join(base, "D3DPERF_EVENTS.xls"))
    if len(events) < 2:
        print("\n== no labels in this trace (run with KYTY_NSIGHT_LABELS=1)")
        return
    # A frame whose labels add up to more than the frame itself was cut off by the capture with
    # labels still open (20261205_031905: frame 3 summed 547 ms in a 6.9 ms frame): left out.
    columns = len(events[0]) - 1
    sums = [sum(num(r[j + 1]) or 0.0 for r in events[1:] if len(r) > j + 1) for j in range(columns)]
    frame_ms = next(([num(v) for v in r[1:]] for r in rows(os.path.join(base, "FRAME.xls"))
                     if r and "frame time" in r[0].lower()), [None] * columns)
    valid = [j for j in range(columns)
             if frame_ms[j] is None or sums[j] <= 1.05 * frame_ms[j]]
    dropped = [j + 1 for j in range(columns) if j not in valid]
    if dropped:
        print(f"\n== frame(s) {dropped} left out: labels add up to more than the frame "
              f"({', '.join(f'{sums[j - 1]:.1f} ms' for j in dropped)})")
    frames = len(valid)
    total = defaultdict(float)
    count = defaultdict(int)
    for r in events[1:]:
        if not r:
            continue
        name = r[0].strip()
        vals = [num(r[j + 1]) or 0.0 for j in valid if len(r) > j + 1]
        total[name] += sum(vals)
        count[name] += 1
    regimes = rows(os.path.join(base, "GPUTRACE_REGIMES.xls"))
    metric = {}
    if regimes:
        header = regimes[0]
        cols = {}
        for key, short in LABEL:
            cols[short] = [i for i, h in enumerate(header) if key in h]
        for r in regimes[1:]:
            if not r:
                continue
            name = r[0].strip().split("/")[-1]
            m = {}
            for short, idx in cols.items():
                vals = [num(r[i]) for i in idx if i < len(r) and num(r[i]) is not None]
                m[short] = sum(vals) / len(vals) if vals else None
            metric[name] = m
    all_ms = sum(total.values())
    print(f"\n== labels by GPU time, ms per frame over {frames} frame(s); {all_ms / max(frames, 1):.2f} ms/frame labelled")
    shorts = [s for _, s in LABEL]
    print(f"  {'label':<34} {'ms/f':>7} {'share':>6} {'n':>6}  " + " ".join(f"{s:>9}" for s in shorts))
    for name, ms in sorted(total.items(), key=lambda kv: -kv[1])[:top]:
        m = metric.get(name, {})
        cells = " ".join(f"{m[s]:>9.3g}" if m.get(s) is not None else f"{'-':>9}" for s in shorts)
        print(f"  {name[:34]:<34} {ms / max(frames, 1):>7.3f} {100 * ms / all_ms if all_ms else 0:>5.1f}% "
              f"{count[name]:>6}  {cells}")


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    root = sys.argv[1]
    base = root if os.path.basename(root.rstrip("\\/")) == "BASE" else os.path.join(root, "BASE")
    top = int(sys.argv[2]) if len(sys.argv) > 2 else 40
    frame_summary(base)
    label_table(base, top)
    return 0


if __name__ == "__main__":
    sys.exit(main())
