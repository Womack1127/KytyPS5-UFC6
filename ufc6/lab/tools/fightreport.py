#!/usr/bin/env python3
"""fightreport.py - Turn a KytyPS5 UFC 6 fight performance log into a standard Markdown report.

Standard library only (Python 3.11/3.12+, Windows & POSIX path safe).

Usage:
    python fightreport.py <log>
    python fightreport.py <logA> --vs <logB>
    python fightreport.py <log> --table runs.csv
    python fightreport.py <log> --exe <emulator.exe> --symbolizer <llvm-symbolizer.exe>
"""

from __future__ import annotations

import argparse
import csv
import math
import os
import re
import statistics
import subprocess
import sys
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any


IMAGE_BASE = 0x140000000

# ---------------------------------------------------------------------------
# Compiled regexes (all log text is treated strictly as untrusted data)
# ---------------------------------------------------------------------------

RE_PRO_SWITCHES = re.compile(r"^Title profile \S+:\s+PS5 Pro switches\b")
RE_TRINITY_ENV = re.compile(r"\bKYTY_TRINITY_MODE\s*=\s*([01])\b")
RE_DLSS_ON = re.compile(r"^DLSS:\s+on,\s+model folder\s+(.+)$")
RE_PSSR2_SIZES = re.compile(
    r"^PSSR2:\s+colour slot \d+\s+(\d+x\d+)\s*->\s*output slot \d+\s+(\d+x\d+)"
)
RE_DLSS_REQ_RENDER = re.compile(r"^DLSS request:\s+render\s+(\d+x\d+)\b")
RE_DLSS_RES_OUTPUT = re.compile(r"^DLSS resource output:\s+(\d+x\d+)\b")
RE_DLSS_LAST_RENDER = re.compile(r"^DLSS:.*last render\s+(\d+x\d+)\b")
RE_CHEAT = re.compile(r"^Successfully applied cheat:\s+(.+)$")
RE_SHADER_REPLACE = re.compile(
    r"^shader-replace:\s+([0-9a-fA-F]+)\s+translation\s+([0-9a-fA-F]+)(?:\s+\((?:exact|iface)\))?\s*->\s*(.+)$"
)
RE_ASYNC_SKIP_RES = re.compile(r"^async-skip:.*\brt0=0x[0-9a-fA-F]+\s+(\d+x\d+)\b")

RE_DEBUG_AB = re.compile(r"^debug-ab:\s+(on|off)\s+at\s+([\d.]+)\s*s\b")
RE_AB_FRAME = re.compile(r"^ab frame\s+(\d+)\s+([01])$")

RE_BDA_CAPTURE = re.compile(r"^bda-capture:")
RE_DISPATCH_DUMP = re.compile(
    r"^(?:dispatch-dump|push-dump|image-churn|image-refresh|queue-sync|chain-breakers):"
)
RE_DEVICE_FAULT = re.compile(r"^(device-fault\S*:.*)$")
RE_GPU_ZONES_LINE = re.compile(r"^\s+gpu-zones\s+([\d.]+)ms/frame:")
RE_GPU_ZONES_REFRESH = re.compile(r"^gpu-zones:")

RE_DRAIN_STATS = re.compile(
    r"^drain-stats:\s+([\d.]+)s\s+frames=(\d+)\s+\(([\d.]+)/s\)\s+presents=(\d+)\s*\|"
    r"\s*full-drain\s+n=(\d+)\s+([\d.]+)ms\s+\(([\d.]+)ms/frame\)\s*\|"
    r"\s*tick-wait\s+n=(\d+)\s+([\d.]+)ms\s+\(([\d.]+)ms/frame\)\s*\|"
    r"\s*priority-wait\s+n=(\d+)\s+([\d.]+)ms\s+\(([\d.]+)ms/frame\)\s*\|"
    r"\s*blocked-poll\s+n=(\d+)\s+([\d.]+)ms\s+\(([\d.]+)ms/frame\)\s*\|"
    r"\s*submit\s+n=(\d+)\s+([\d.]+)ms\s+\(([\d.]+)ms/frame\)\s*\|"
    r"\s*queue-lock-wait\s+n=(\d+)\s+([\d.]+)ms\s+\(([\d.]+)ms/frame\)\s*\|"
    r"\s*gpu-busy\s+n=(\d+)\s+([\d.]+)ms\s+\(([\d.]+)ms/frame\)\s*\|"
    r"\s*gpu-gap\s+n=(\d+)\s+([\d.]+)ms\s+\(([\d.]+)ms/frame\)\s*\|"
    r"\s*readback\s+n=(\d+)\s+([\d.]+)MiB"
)
RE_FRAME_TIMES = re.compile(
    r"^\s+frame-times\s+p50=([\d.]+)ms\s+p95=([\d.]+)ms\s+p99=([\d.]+)ms\s+max=([\d.]+)ms"
    r"(?:\s+>=25ms=(\d+)\s+of\s+(\d+)\s+\(([\d.]+)%\))?"
)
RE_WORKLOAD = re.compile(
    r"^\s+workload\s+at=(\S+)\s+draws/f=(\d+)\s+dispatches/f=(\d+)\s+submits/f=([\d.]+)"
    r".*?\bpipelines=(\d+)\s+\(([\d.]+)ms\)\s+shaders=(\d+)"
)
RE_SHADER_COMPILE_IND = re.compile(
    r"^\s+shader-compile\s+\S+\s+\S+\s+n=(\d+)\s+([\d.]+)ms"
)

RE_COMPUTE_CHAIN = re.compile(
    r"^compute chain:\s+(\d+)\s+of\s+(\d+)\s+dispatches without barriers before them\s+\(([\d.]+)%\),\s+(\d+)\s+ended a rendering instance"
)
RE_CHAIN_DEPS = re.compile(r"^chain-deps\s+\d+\s*s:\s+([^|]+)")
RE_CHAIN_FLUSH = re.compile(r"^chain-flush\s+\d+\s*s:\s+(.+)$")
RE_DEFER_READS = re.compile(
    r"^defer-reads\s+\d+\s*s:\s+checks=(\d+)\s+deferred=(\d+)\s+flushes=(\d+)\s+"
    r"unsupported=(\d+)\s+gave-up=(\d+)\s+off=(\d+)\s+fallback=(\d+)\s+([\d.]+)\s*ms,\s*"
    r"interrupts while deferred=(\d+),\s*sites=(\d+)"
)
RE_HITCH = re.compile(r"^hitch:\s+frame\s+(\d+)\s+took\s+([\d.]+)\s*ms:\s*(.+)$")
# Logs up to v1.3.7-test5: "full-drain n=2 21.9ms readback n=10 0.9MiB ...".
RE_HITCH_CAUSE = re.compile(r"([a-z][a-z0-9-]+)\s+n=(\d+)\s+([\d.]+)(ms|MiB)")
# Newer ones: "draws=4100 shader 31.9ms n=2 other 24.1ms card-busy 14.0ms mostly: building a shader" ("+" behind a time: it
# began before the frame). "card-busy" is the card's work beside the parts, not one of them.
RE_HITCH_WORDS = re.compile(r"\s(?:mostly|largest): .*$")
RE_HITCH_PART = re.compile(r"(?<!\S)([a-z][a-z-]*) ([\d.]+)ms\+?(?!\S)")


def hitch_causes(text: str) -> list[tuple[str, float, str]]:
    """The parts of a "hitch:" line behind "took X ms:", as (name, value, unit)."""
    words = RE_HITCH_WORDS.search(text)
    if words is None:
        return [(m.group(1), float(m.group(3)), m.group(4)) for m in RE_HITCH_CAUSE.finditer(text)]
    return [
        (m.group(1), float(m.group(2)), "ms")
        for m in RE_HITCH_PART.finditer(text[: words.start()])
        if m.group(1) != "card-busy"
    ]

RE_BUILD_HEADER = re.compile(r"^---\s*Build\s*---$")
RE_FATAL_HEADER = re.compile(r"^---\s*Fatal Error\s*---$")
RE_STACK_LINE = re.compile(r"^stack:\s+(.+)$")
RE_FILE_LINE = re.compile(r"\bin\s+(.+?:(\d+))\s*$")
RE_KV_INT = re.compile(r"([a-z][a-z0-9-]*)=(\d+)")


# ---------------------------------------------------------------------------
# Data models
# ---------------------------------------------------------------------------

@dataclass
class RunSetup:
    filename: str
    mode: str = "base"  # "base" | "Pro"
    output_res: str = "1920x1080"
    render_res: str = "1920x1080"
    upscaler: str = "none"  # "none" | "DLSS (quality)" | "DLAA" | "base DLSS (quality)" etc.
    gpu_zones: bool = False
    crowd: bool = False
    full_shadows: bool = False
    shader_replaces: list[tuple[str, str]] = field(default_factory=list)  # (hash, translation)
    cheats: list[str] = field(default_factory=list)
    ab_feature: str | None = None
    ab_active_in_log: bool = False
    debug_flags: list[str] = field(default_factory=list)
    disagreements: list[str] = field(default_factory=list)

    @property
    def is_clean(self) -> bool:
        return len(self.debug_flags) == 0


@dataclass
class WindowStats:
    index: int  # 1-based
    line_no: int
    duration_s: float
    frames: int
    fps: float
    presents: int
    full_drain_n: int
    full_drain_ms_f: float
    tick_wait_ms_f: float
    submit_n: int
    submit_ms_f: float
    gpu_busy_ms_f: float
    gpu_gap_ms_f: float
    readback_mib: float
    p50_ms: float | None = None
    p95_ms: float | None = None
    p99_ms: float | None = None
    max_ms: float | None = None
    over_25ms_pct: float | None = None
    wall_time: str | None = None
    draws_per_f: int | None = None
    dispatches_per_f: int | None = None
    submits_per_f: float | None = None
    pipelines: int | None = None
    pipelines_ms: float | None = None
    shaders: int | None = None
    shader_compile_n: int = 0
    shader_compile_ms: float = 0.0
    has_gpu_zones: bool = False
    classification: str = "fight"  # "menu" | "transition" | "fight"
    class_reason: str = ""


@dataclass
class ABSegment:
    index: int
    state: int  # 1 = ON, 0 = OFF
    frames: int
    duration_s: float
    fps: float
    p50_ms: float
    p95_ms: float
    dts_ms: list[float]
    start_line: int
    end_line: int


@dataclass
class ABPair:
    on_seg: ABSegment
    off_seg: ABSegment
    delta_fps: float
    delta_p50_ms: float
    delta_p95_ms: float


@dataclass
class ABResult:
    feature: str
    toggles: int
    total_segments: int
    fight_segments: int
    on_fps: float
    off_fps: float
    on_p50_ms: float
    off_p50_ms: float
    on_p95_ms: float
    off_p95_ms: float
    pairs: list[ABPair]
    on_wins: int
    median_delta_fps: float
    mean_delta_fps: float
    note: str = ""


@dataclass
class EngineStats:
    compute_chain_no_barrier: int | None = None
    compute_chain_total: int | None = None
    compute_chain_pct: float | None = None
    compute_chain_ended_render: int | None = None
    chain_deps_totals: Counter[str] = field(default_factory=Counter)
    chain_flush_totals: Counter[str] = field(default_factory=Counter)
    defer_reads_samples: int = 0
    defer_reads_checks: int = 0
    defer_reads_deferred: int = 0
    defer_reads_flushes: int = 0
    defer_reads_fallback_n: int = 0
    defer_reads_fallback_ms: float = 0.0
    defer_reads_max_sites: int = 0
    hitches_total: int = 0
    hitches_fight: int = 0
    worst_hitch_ms: float = 0.0
    worst_hitch_frame: int = 0
    worst_fight_hitch_ms: float = 0.0
    worst_fight_hitch_frame: int = 0
    hitch_causes: Counter[str] = field(default_factory=Counter)
    hitch_dominant_causes: Counter[str] = field(default_factory=Counter)
    fight_shader_compiles_n: int = 0
    fight_shader_compiles_ms: float = 0.0
    fight_workload_shaders: int = 0
    fight_workload_pipelines: int = 0


@dataclass
class CrashBlock:
    build: str | None
    message: str
    file_line: str | None
    raw_addresses: list[str]
    symbolized_frames: list[tuple[str, str]] = field(default_factory=list)  # (addr, symbol)


@dataclass
class CrashInfo:
    crashed: bool = False
    device_fault_lines: list[str] = field(default_factory=list)
    blocks: list[CrashBlock] = field(default_factory=list)


@dataclass
class FightSummary:
    fight_windows: list[WindowStats]
    total_windows: int
    fps_mean: float | None = None
    fps_min: float | None = None
    fps_max: float | None = None
    gpu_busy_mean: float | None = None
    gpu_busy_min: float | None = None
    gpu_busy_max: float | None = None
    gpu_gap_mean: float | None = None
    submits_per_f_mean: float | None = None
    readback_mib_mean: float | None = None
    full_drains_per_f_mean: float | None = None
    draws_per_f_mean: float | None = None
    dispatches_per_f_mean: float | None = None
    p50_median: float | None = None
    p95_median: float | None = None
    p99_median: float | None = None
    max_ms_worst: float | None = None


@dataclass
class ParsedLog:
    path: str
    setup: RunSetup
    windows: list[WindowStats]
    summary: FightSummary
    ab: ABResult | None
    engine: EngineStats
    crash: CrashInfo


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def _basename_any(path_str: str) -> str:
    """Return basename for either Windows or POSIX paths."""
    cleaned = path_str.replace("\\", "/").rstrip("/")
    return cleaned.rsplit("/", 1)[-1] if "/" in cleaned else cleaned


def _short_source_loc(raw_loc: str) -> str:
    """Turn a Windows/POSIX full source path + :line into filename:line."""
    cleaned = raw_loc.replace("\\", "/")
    return cleaned.rsplit("/", 1)[-1] if "/" in cleaned else cleaned


def _percentile(sorted_vals: list[float], pct: float) -> float:
    if not sorted_vals:
        return 0.0
    idx = int(round((pct / 100.0) * (len(sorted_vals) - 1)))
    idx = max(0, min(len(sorted_vals) - 1, idx))
    return sorted_vals[idx]


def _parse_res(res: str) -> tuple[int, int] | None:
    m = re.match(r"^(\d+)x(\d+)$", res)
    if not m:
        return None
    return int(m.group(1)), int(m.group(2))


def _infer_dlss_preset(render_res: str, output_res: str) -> str | None:
    r = _parse_res(render_res)
    o = _parse_res(output_res)
    if not r or not o or o[0] == 0:
        return None
    ratio = r[0] / o[0]
    if ratio >= 0.95:
        return "dlaa"
    if ratio >= 0.62:
        return "quality"
    if ratio >= 0.54:
        return "balanced"
    if ratio >= 0.42:
        return "perf"
    return "ultraperf"


def _parse_filename_tokens(filename: str) -> dict[str, Any]:
    stem = _basename_any(filename)
    if stem.lower().endswith(".log"):
        stem = stem[:-4]
    tokens = [t.lower() for t in stem.split("_") if t]
    tok_set = set(tokens)

    mode = "Pro" if "pro" in tok_set else "base"
    basedlss = "basedlss" in tok_set

    # Resolution from filename (Play-perf.cmd rules)
    if "native1440" in tok_set:
        output_res = "2560x1440"
        render_res = "2560x1440"
    elif "1440" in tok_set:
        output_res = "1920x1080"
        render_res = "2560x1440"
    elif "plus" in tok_set:
        output_res = "1920x1080"
        render_res = "1944x1096"
    elif "900" in tok_set:
        output_res = "1920x1080"
        render_res = "1600x900"
    else:
        output_res = "1920x1080"
        render_res = "1920x1080"

    preset = None
    for p in ("ultraperf", "balanced", "quality", "dlaa", "perf"):
        if p in tok_set and not (p == "perf" and tokens.index("perf") <= 2):
            preset = p
            break
    if (mode == "Pro" or basedlss) and preset is None:
        preset = "perf"

    gpu_zones = not ("nozones" in tok_set or "nsight" in tok_set)
    crowd = "crowd" in tok_set
    full_shadows = "fullshadows" in tok_set

    ab_features = [t[3:] for t in tokens if t.startswith("ab-") and len(t) > 3]
    ab_feature = ",".join(ab_features) if ab_features else None

    debug_tokens = []
    for dt in ("pcfdump", "cloth", "procapture", "churn", "refresh", "queuesync", "breakers", "barriers"):
        if dt in tok_set:
            debug_tokens.append(dt)

    return {
        "mode": mode,
        "basedlss": basedlss,
        "output_res": output_res,
        "render_res": render_res,
        "preset": preset,
        "gpu_zones": gpu_zones,
        "crowd": crowd,
        "full_shadows": full_shadows,
        "ab_feature": ab_feature,
        "debug_tokens": debug_tokens,
    }


# ---------------------------------------------------------------------------
# Fight window classification
# ---------------------------------------------------------------------------

def classify_windows(windows: list[WindowStats]) -> None:
    """Classify each 30 s drain-stats window as menu, transition, or fight.

    Rule:
      1. Menu: fps >= 70.0 OR gpu-busy < 10.0 ms/f OR (draws/f present and < 500).
      2. Transition/loading (partly menu or heavy initial compile):
         - pipelines >= 200 in the window, OR
         - draws/f present and < 1800, OR
         - first non-menu window (when >= 2 non-menu windows exist) whose gpu-busy
           is < 85% of the median gpu-busy of the remaining non-menu windows.
      3. Fight: all remaining windows.
    """
    if not windows:
        return

    non_menu_indices: list[int] = []
    for idx, w in enumerate(windows):
        reasons = []
        if w.fps >= 70.0:
            reasons.append(f"fps={w.fps:.1f}>=70")
        if w.gpu_busy_ms_f < 10.0:
            reasons.append(f"gpu-busy={w.gpu_busy_ms_f:.2f}<10ms")
        if w.draws_per_f is not None and w.draws_per_f < 500:
            reasons.append(f"draws/f={w.draws_per_f}<500")
        if reasons:
            w.classification = "menu"
            w.class_reason = ", ".join(reasons)
        else:
            non_menu_indices.append(idx)

    # Check transition/loading on non-menu windows
    for pos, idx in enumerate(non_menu_indices):
        w = windows[idx]
        reasons = []
        if w.pipelines is not None and w.pipelines >= 200:
            reasons.append(f"pipelines={w.pipelines}>=200")
        if w.draws_per_f is not None and w.draws_per_f < 1800:
            reasons.append(f"draws/f={w.draws_per_f}<1800")
        if pos == 0 and len(non_menu_indices) >= 2:
            rest_busy = [windows[i].gpu_busy_ms_f for i in non_menu_indices[1:]]
            med_busy = statistics.median(rest_busy)
            if med_busy > 0 and w.gpu_busy_ms_f < 0.85 * med_busy:
                reasons.append(f"first post-menu gpu-busy {w.gpu_busy_ms_f:.1f}<85% of {med_busy:.1f}ms")
        if reasons:
            w.classification = "transition"
            w.class_reason = ", ".join(reasons)
        else:
            w.classification = "fight"
            w.class_reason = "fight"


def summarize_fight(windows: list[WindowStats]) -> FightSummary:
    fight = [w for w in windows if w.classification == "fight"]
    summary = FightSummary(fight_windows=fight, total_windows=len(windows))
    if not fight:
        return summary

    fps_vals = [w.fps for w in fight]
    busy_vals = [w.gpu_busy_ms_f for w in fight]
    gap_vals = [w.gpu_gap_ms_f for w in fight]
    submits_vals = [
        w.submits_per_f if w.submits_per_f is not None else (w.submit_n / w.frames if w.frames else 0.0)
        for w in fight
    ]
    rb_vals = [w.readback_mib for w in fight]
    fd_vals = [w.full_drain_n / w.frames if w.frames else 0.0 for w in fight]

    summary.fps_mean = statistics.mean(fps_vals)
    summary.fps_min = min(fps_vals)
    summary.fps_max = max(fps_vals)
    summary.gpu_busy_mean = statistics.mean(busy_vals)
    summary.gpu_busy_min = min(busy_vals)
    summary.gpu_busy_max = max(busy_vals)
    summary.gpu_gap_mean = statistics.mean(gap_vals)
    summary.submits_per_f_mean = statistics.mean(submits_vals)
    summary.readback_mib_mean = statistics.mean(rb_vals)
    summary.full_drains_per_f_mean = statistics.mean(fd_vals)

    draws_vals = [w.draws_per_f for w in fight if w.draws_per_f is not None]
    disp_vals = [w.dispatches_per_f for w in fight if w.dispatches_per_f is not None]
    if draws_vals:
        summary.draws_per_f_mean = statistics.mean(draws_vals)
    if disp_vals:
        summary.dispatches_per_f_mean = statistics.mean(disp_vals)

    p50_vals = [w.p50_ms for w in fight if w.p50_ms is not None]
    p95_vals = [w.p95_ms for w in fight if w.p95_ms is not None]
    p99_vals = [w.p99_ms for w in fight if w.p99_ms is not None]
    max_vals = [w.max_ms for w in fight if w.max_ms is not None]
    if p50_vals:
        summary.p50_median = statistics.median(p50_vals)
    if p95_vals:
        summary.p95_median = statistics.median(p95_vals)
    if p99_vals:
        summary.p99_median = statistics.median(p99_vals)
    if max_vals:
        summary.max_ms_worst = max(max_vals)

    return summary


# ---------------------------------------------------------------------------
# A/B analysis
# ---------------------------------------------------------------------------

def analyze_ab(
    ab_frames: list[tuple[int, int, int]],
    debug_ab_count: int,
    feature_name: str,
    fight_start_line: int | None,
) -> ABResult | None:
    if not ab_frames and debug_ab_count == 0:
        return None
    if len(ab_frames) < 2:
        return None

    # Build contiguous ON/OFF segments from `ab frame <ns> <0|1>`
    raw_segs: list[tuple[int, list[tuple[int, int]]]] = []
    cur_state: int | None = None
    cur_items: list[tuple[int, int]] = []
    for ts_ns, state, line_no in ab_frames:
        if state != cur_state:
            if cur_items and cur_state is not None:
                raw_segs.append((cur_state, cur_items))
            cur_state = state
            cur_items = [(ts_ns, line_no)]
        else:
            cur_items.append((ts_ns, line_no))
    if cur_items and cur_state is not None:
        raw_segs.append((cur_state, cur_items))

    segments: list[ABSegment] = []
    for idx, (st, items) in enumerate(raw_segs):
        if len(items) < 2:
            continue
        dur_s = (items[-1][0] - items[0][0]) / 1e9
        if dur_s <= 0:
            continue
        dts_ms = [
            (items[i][0] - items[i - 1][0]) / 1e6
            for i in range(1, len(items))
            if items[i][0] >= items[i - 1][0]
        ]
        if not dts_ms:
            continue
        dts_sorted = sorted(dts_ms)
        fps = (len(items) - 1) / dur_s
        segments.append(
            ABSegment(
                index=idx,
                state=st,
                frames=len(items),
                duration_s=dur_s,
                fps=fps,
                p50_ms=statistics.median(dts_sorted),
                p95_ms=_percentile(dts_sorted, 95.0),
                dts_ms=dts_ms,
                start_line=items[0][1],
                end_line=items[-1][1],
            )
        )

    # Filter out menu (fps >= 70) and short/truncated trailing segments (< 5 s)
    fight_segs = [
        s for s in segments
        if s.duration_s >= 5.0 and s.fps < 70.0
    ]
    # If we know where fight windows start (after menu/transition), note steady fight vs all non-menu
    if fight_start_line is not None:
        steady_segs = [s for s in fight_segs if s.end_line >= fight_start_line]
        # Keep non-menu segments that overlap fight or post-menu; prefer steady fight if >= 4 segments
        if len(steady_segs) >= 4:
            used_segs = steady_segs
            note = (
                f"Used {len(used_segs)} complete (>=5s, <70 fps) segments from fight start "
                f"(line {fight_start_line}+), paired as non-overlapping adjacent ON/OFF windows."
            )
        else:
            used_segs = fight_segs
            note = (
                f"Used {len(used_segs)} complete (>=5s, <70 fps) non-menu segments, "
                "paired as non-overlapping adjacent ON/OFF windows."
            )
    else:
        used_segs = fight_segs
        note = (
            f"Used {len(used_segs)} complete (>=5s, <70 fps) non-menu segments, "
            "paired as non-overlapping adjacent ON/OFF windows."
        )

    if len(used_segs) < 2:
        return None

    # Pair adjacent non-overlapping opposite-state segments
    pairs: list[ABPair] = []
    i = 0
    while i < len(used_segs) - 1:
        a, b = used_segs[i], used_segs[i + 1]
        if a.state != b.state:
            on_s = a if a.state == 1 else b
            off_s = a if a.state == 0 else b
            pairs.append(
                ABPair(
                    on_seg=on_s,
                    off_seg=off_s,
                    delta_fps=on_s.fps - off_s.fps,
                    delta_p50_ms=on_s.p50_ms - off_s.p50_ms,
                    delta_p95_ms=on_s.p95_ms - off_s.p95_ms,
                )
            )
            i += 2
        else:
            i += 1

    if not pairs:
        return None

    on_segs = [p.on_seg for p in pairs]
    off_segs = [p.off_seg for p in pairs]
    on_dts = sorted(dt for s in on_segs for dt in s.dts_ms)
    off_dts = sorted(dt for s in off_segs for dt in s.dts_ms)

    on_total_dur = sum(s.duration_s for s in on_segs)
    off_total_dur = sum(s.duration_s for s in off_segs)
    on_fps = sum(s.frames - 1 for s in on_segs) / on_total_dur if on_total_dur > 0 else 0.0
    off_fps = sum(s.frames - 1 for s in off_segs) / off_total_dur if off_total_dur > 0 else 0.0

    deltas = [p.delta_fps for p in pairs]
    on_wins = sum(1 for d in deltas if d > 0)

    return ABResult(
        feature=feature_name,
        toggles=debug_ab_count,
        total_segments=len(segments),
        fight_segments=len(used_segs),
        on_fps=on_fps,
        off_fps=off_fps,
        on_p50_ms=statistics.median(on_dts) if on_dts else 0.0,
        off_p50_ms=statistics.median(off_dts) if off_dts else 0.0,
        on_p95_ms=_percentile(on_dts, 95.0) if on_dts else 0.0,
        off_p95_ms=_percentile(off_dts, 95.0) if off_dts else 0.0,
        pairs=pairs,
        on_wins=on_wins,
        median_delta_fps=statistics.median(deltas),
        mean_delta_fps=statistics.mean(deltas),
        note=note,
    )


# ---------------------------------------------------------------------------
# Stack symbolization
# ---------------------------------------------------------------------------

def symbolize_addresses(
    addresses: list[str],
    exe_path: str,
    symbolizer_path: str,
) -> dict[str, str]:
    """Call llvm-symbolizer once with all return addresses (address - 1) on stdin."""
    unique_addrs: list[str] = []
    seen: set[str] = set()
    for a in addresses:
        if a not in seen:
            seen.add(a)
            unique_addrs.append(a)

    if not unique_addrs:
        return {}

    query_lines: list[str] = []
    for a in unique_addrs:
        try:
            val = int(a, 16)
            query_val = val - 1 if val > 0 else val
            query_lines.append(hex(query_val))
        except ValueError:
            query_lines.append(a)

    stdin_data = "\n".join(query_lines) + "\n"
    try:
        proc = subprocess.run(
            [symbolizer_path, f"--obj={exe_path}"],
            input=stdin_data,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=30,
            check=False,
        )
    except OSError as exc:
        return {a: f"(symbolizer failed: {exc})" for a in unique_addrs}
    except subprocess.TimeoutExpired:
        return {a: "(symbolizer timed out)" for a in unique_addrs}

    if proc.returncode != 0 and not proc.stdout.strip():
        err = proc.stderr.strip() or f"exit {proc.returncode}"
        return {a: f"(symbolizer error: {err})" for a in unique_addrs}

    # llvm-symbolizer prints blocks separated by blank lines:
    #   FunctionName(...)
    #   file:line:col  (or ??:0:0)
    raw_blocks = re.split(r"\r?\n\r?\n", proc.stdout.strip())
    mapping: dict[str, str] = {}
    for addr, blk in zip(unique_addrs, raw_blocks):
        blk_lines = [ln.strip() for ln in blk.splitlines() if ln.strip()]
        if not blk_lines:
            mapping[addr] = "??"
            continue
        func = blk_lines[0]
        loc = blk_lines[1] if len(blk_lines) > 1 else ""
        if func == "??" or not func:
            try:
                val = int(addr, 16)
                if val < IMAGE_BASE or val >= IMAGE_BASE + 0x40000000:
                    mapping[addr] = "?? (external module)"
                else:
                    mapping[addr] = "??"
            except ValueError:
                mapping[addr] = "??"
        else:
            if loc and not loc.startswith("??"):
                mapping[addr] = f"{func} ({_short_source_loc(loc)})"
            else:
                mapping[addr] = func

    for addr in unique_addrs:
        mapping.setdefault(addr, "??")
    return mapping


# ---------------------------------------------------------------------------
# Main log parser
# ---------------------------------------------------------------------------

def parse_log(
    log_path: str | Path,
    exe_path: str | None = None,
    symbolizer_path: str | None = None,
) -> ParsedLog:
    path_str = str(log_path)
    filename = _basename_any(path_str)
    fn_info = _parse_filename_tokens(filename)

    setup = RunSetup(filename=filename)
    windows: list[WindowStats] = []
    engine = EngineStats()
    crash = CrashInfo()

    # Track log-derived setup facts
    log_pro_switches = False
    log_trinity_val: int | None = None
    log_dlss_on = False
    log_pssr_render: str | None = None
    log_pssr_output: str | None = None
    log_dlss_render: str | None = None
    log_dlss_output: str | None = None
    log_native1440_cheat = False
    log_no_crowd_cheat = False
    log_quarter_shadows_cheat = False
    log_has_gpu_zones = False
    log_async_res_counts: Counter[str] = Counter()

    bda_capture_count = 0
    dispatch_dump_counts: Counter[str] = Counter()
    ab_frames: list[tuple[int, int, int]] = []
    debug_ab_count = 0

    hitches: list[tuple[int, int, float, list[tuple[str, float, str]]]] = []
    # (line_no, frame_num, took_ms, [(cause, val, unit), ...])

    current_window: WindowStats | None = None
    pending_build: str | None = None
    expecting_build_line = False
    expecting_fatal_msg = False
    current_crash_block: CrashBlock | None = None

    with open(path_str, "r", encoding="utf-8", errors="replace") as fh:
        for line_no, raw_line in enumerate(fh, start=1):
            line = raw_line.rstrip("\r\n")

            # Of another thread than the blocks below, so they can stand inside one (forkread.py reads them).
            if line.startswith(("fork-draws", "fork-runs:")):
                continue

            # --- Crash block state machine ---
            if expecting_build_line:
                pending_build = line.strip()
                expecting_build_line = False
                continue

            if expecting_fatal_msg:
                msg = line.strip()
                m_loc = RE_FILE_LINE.search(msg)
                floc = _short_source_loc(m_loc.group(1)) if m_loc else None
                current_crash_block = CrashBlock(
                    build=pending_build,
                    message=msg,
                    file_line=floc,
                    raw_addresses=[],
                )
                crash.blocks.append(current_crash_block)
                crash.crashed = True
                expecting_fatal_msg = False
                continue

            if current_crash_block is not None:
                m_stack = RE_STACK_LINE.match(line)
                if m_stack:
                    addrs = [tok for tok in m_stack.group(1).split() if tok.startswith("0x")]
                    current_crash_block.raw_addresses = addrs
                    current_crash_block = None
                    continue
                current_crash_block = None

            if RE_BUILD_HEADER.match(line):
                expecting_build_line = True
                continue

            if RE_FATAL_HEADER.match(line):
                expecting_fatal_msg = True
                continue

            # --- Fast-path for high-frequency lines ---
            if line.startswith("gpu-zones:"):
                log_has_gpu_zones = True
                continue

            if line.startswith("ab frame "):
                m_af = RE_AB_FRAME.match(line)
                if m_af:
                    ab_frames.append((int(m_af.group(1)), int(m_af.group(2)), line_no))
                continue

            # --- Indented lines inside a drain-stats block ---
            if current_window is not None and (line.startswith("  ") or line.startswith("\t")):
                m_ft = RE_FRAME_TIMES.match(line)
                if m_ft:
                    current_window.p50_ms = float(m_ft.group(1))
                    current_window.p95_ms = float(m_ft.group(2))
                    current_window.p99_ms = float(m_ft.group(3))
                    current_window.max_ms = float(m_ft.group(4))
                    if m_ft.group(7) is not None:
                        current_window.over_25ms_pct = float(m_ft.group(7))
                    continue

                m_wl = RE_WORKLOAD.match(line)
                if m_wl:
                    current_window.wall_time = m_wl.group(1)
                    current_window.draws_per_f = int(m_wl.group(2))
                    current_window.dispatches_per_f = int(m_wl.group(3))
                    current_window.submits_per_f = float(m_wl.group(4))
                    current_window.pipelines = int(m_wl.group(5))
                    current_window.pipelines_ms = float(m_wl.group(6))
                    current_window.shaders = int(m_wl.group(7))
                    continue

                if RE_GPU_ZONES_LINE.match(line):
                    current_window.has_gpu_zones = True
                    log_has_gpu_zones = True
                    continue

                m_sc = RE_SHADER_COMPILE_IND.match(line)
                if m_sc:
                    current_window.shader_compile_n += int(m_sc.group(1))
                    current_window.shader_compile_ms += float(m_sc.group(2))
                    continue

                continue
            else:
                current_window = None

            # --- drain-stats header ---
            if line.startswith("drain-stats:"):
                m_ds = RE_DRAIN_STATS.match(line)
                if m_ds:
                    w = WindowStats(
                        index=len(windows) + 1,
                        line_no=line_no,
                        duration_s=float(m_ds.group(1)),
                        frames=int(m_ds.group(2)),
                        fps=float(m_ds.group(3)),
                        presents=int(m_ds.group(4)),
                        full_drain_n=int(m_ds.group(5)),
                        full_drain_ms_f=float(m_ds.group(7)),
                        tick_wait_ms_f=float(m_ds.group(10)),
                        submit_n=int(m_ds.group(17)),
                        submit_ms_f=float(m_ds.group(19)),
                        gpu_busy_ms_f=float(m_ds.group(25)),
                        gpu_gap_ms_f=float(m_ds.group(28)),
                        readback_mib=float(m_ds.group(30)),
                    )
                    windows.append(w)
                    current_window = w
                continue

            # --- Setup & debug lines ---
            if RE_PRO_SWITCHES.match(line):
                log_pro_switches = True
                continue

            m_tr = RE_TRINITY_ENV.search(line)
            if m_tr:
                log_trinity_val = int(m_tr.group(1))

            if RE_DLSS_ON.match(line):
                log_dlss_on = True
                continue

            m_pssr = RE_PSSR2_SIZES.match(line)
            if m_pssr:
                log_dlss_on = True
                log_pssr_render = m_pssr.group(1)
                log_pssr_output = m_pssr.group(2)
                continue

            m_dreq = RE_DLSS_REQ_RENDER.match(line)
            if m_dreq:
                log_dlss_on = True
                log_dlss_render = m_dreq.group(1)
                continue

            m_dout = RE_DLSS_RES_OUTPUT.match(line)
            if m_dout:
                log_dlss_on = True
                log_dlss_output = m_dout.group(1)
                continue

            m_dlast = RE_DLSS_LAST_RENDER.match(line)
            if m_dlast:
                log_dlss_on = True
                log_dlss_render = m_dlast.group(1)
                continue

            m_ch = RE_CHEAT.match(line)
            if m_ch:
                cheat_name = m_ch.group(1).strip()
                setup.cheats.append(cheat_name)
                low = cheat_name.lower()
                if "output 2560x1440" in low or "native 1440" in low:
                    log_native1440_cheat = True
                if low.startswith("no crowd"):
                    log_no_crowd_cheat = True
                if low.startswith("shadows quarter"):
                    log_quarter_shadows_cheat = True
                if low.startswith("dlss:"):
                    log_dlss_on = True
                continue

            m_sr = RE_SHADER_REPLACE.match(line)
            if m_sr:
                setup.shader_replaces.append((m_sr.group(1), m_sr.group(2)))
                continue

            m_as = RE_ASYNC_SKIP_RES.match(line)
            if m_as:
                log_async_res_counts[m_as.group(1)] += 1
                continue

            if RE_DEBUG_AB.match(line):
                debug_ab_count += 1
                continue

            if RE_BDA_CAPTURE.match(line):
                bda_capture_count += 1
                continue

            m_dd = RE_DISPATCH_DUMP.match(line)
            if m_dd:
                tag = line.split(":", 1)[0]
                dispatch_dump_counts[tag] += 1
                continue

            m_df = RE_DEVICE_FAULT.match(line)
            if m_df:
                crash.device_fault_lines.append(m_df.group(1))
                continue

            # --- Engine stats ---
            m_cc = RE_COMPUTE_CHAIN.match(line)
            if m_cc:
                engine.compute_chain_no_barrier = int(m_cc.group(1))
                engine.compute_chain_total = int(m_cc.group(2))
                engine.compute_chain_pct = float(m_cc.group(3))
                engine.compute_chain_ended_render = int(m_cc.group(4))
                continue

            m_cd = RE_CHAIN_DEPS.match(line)
            if m_cd:
                for k, v in RE_KV_INT.findall(m_cd.group(1)):
                    engine.chain_deps_totals[k] += int(v)
                continue

            m_cf = RE_CHAIN_FLUSH.match(line)
            if m_cf:
                for k, v in RE_KV_INT.findall(m_cf.group(1)):
                    engine.chain_flush_totals[k] += int(v)
                continue

            m_dr = RE_DEFER_READS.match(line)
            if m_dr:
                engine.defer_reads_samples += 1
                engine.defer_reads_checks += int(m_dr.group(1))
                engine.defer_reads_deferred += int(m_dr.group(2))
                engine.defer_reads_flushes += int(m_dr.group(3))
                engine.defer_reads_fallback_n += int(m_dr.group(7))
                engine.defer_reads_fallback_ms += float(m_dr.group(8))
                engine.defer_reads_max_sites = max(engine.defer_reads_max_sites, int(m_dr.group(10)))
                continue

            m_h = RE_HITCH.match(line)
            if m_h:
                frame_num = int(m_h.group(1))
                took_ms = float(m_h.group(2))
                causes = hitch_causes(m_h.group(3))
                hitches.append((line_no, frame_num, took_ms, causes))
                continue

    # -----------------------------------------------------------------------
    # Reconcile setup: log wins over filename when they disagree
    # -----------------------------------------------------------------------
    # 1. Mode (base vs Pro)
    if log_trinity_val is not None:
        log_mode = "Pro" if log_trinity_val == 1 else "base"
    elif log_pro_switches:
        log_mode = "Pro"
    else:
        log_mode = "base"

    setup.mode = log_mode
    if fn_info["mode"] != log_mode:
        setup.disagreements.append(
            f"mode: filename says `{fn_info['mode']}`, log shows `{log_mode}` (using log)"
        )

    # 2. Output & render resolution
    log_out_res = log_pssr_output or log_dlss_output or ("2560x1440" if log_native1440_cheat else None)
    log_ren_res = log_pssr_render or log_dlss_render
    if log_ren_res is None and log_native1440_cheat:
        log_ren_res = "2560x1440"

    if log_out_res is not None:
        setup.output_res = log_out_res
        if fn_info["output_res"] != log_out_res:
            setup.disagreements.append(
                f"output resolution: filename says `{fn_info['output_res']}`, log shows `{log_out_res}` (using log)"
            )
    else:
        setup.output_res = fn_info["output_res"]

    if log_ren_res is not None:
        setup.render_res = log_ren_res
        # Only flag render res disagreement if filename didn't imply a DLSS preset scaling
        if fn_info["preset"] is None and fn_info["render_res"] != log_ren_res:
            setup.disagreements.append(
                f"render resolution: filename says `{fn_info['render_res']}`, log shows `{log_ren_res}` (using log)"
            )
    else:
        setup.render_res = fn_info["render_res"]

    # 3. Upscaler
    if log_dlss_on:
        inferred_preset = _infer_dlss_preset(setup.render_res, setup.output_res)
        preset = inferred_preset or fn_info["preset"] or "unknown"
        if inferred_preset and fn_info["preset"] and inferred_preset != fn_info["preset"]:
            setup.disagreements.append(
                f"upscaler preset: filename says `{fn_info['preset']}`, log sizes imply `{inferred_preset}` (using log)"
            )
        if setup.mode == "base":
            setup.upscaler = f"base DLSS ({preset})"
        elif preset == "dlaa":
            setup.upscaler = "DLAA"
        else:
            setup.upscaler = f"DLSS ({preset})"
    else:
        setup.upscaler = "none"
        if fn_info["basedlss"] or fn_info["mode"] == "Pro":
            setup.disagreements.append(
                "upscaler: filename implies DLSS, but no DLSS/PSSR lines found in log (using log: none)"
            )

    # 4. GPU zones
    if windows:
        log_zones = log_has_gpu_zones or any(w.has_gpu_zones for w in windows)
        setup.gpu_zones = log_zones
        if fn_info["gpu_zones"] != log_zones:
            setup.disagreements.append(
                f"GPU zones: filename implies `{'on' if fn_info['gpu_zones'] else 'off'}`, "
                f"log shows `{'on' if log_zones else 'off'}` (using log)"
            )
    else:
        setup.gpu_zones = log_has_gpu_zones or fn_info["gpu_zones"]

    # 5. Crowd & full shadows (log cheats win when cheats are present)
    if setup.cheats:
        log_crowd = not log_no_crowd_cheat
        log_full_shadows = not log_quarter_shadows_cheat
        setup.crowd = log_crowd
        setup.full_shadows = log_full_shadows
        if fn_info["crowd"] != log_crowd:
            setup.disagreements.append(
                f"crowd: filename implies `{'on' if fn_info['crowd'] else 'off'}`, "
                f"log cheats show `{'on' if log_crowd else 'off'}` (using log)"
            )
        if fn_info["full_shadows"] != log_full_shadows:
            setup.disagreements.append(
                f"full shadows: filename implies `{'on' if fn_info['full_shadows'] else 'off'}`, "
                f"log cheats show `{'on' if log_full_shadows else 'off'}` (using log)"
            )
    else:
        setup.crowd = fn_info["crowd"]
        setup.full_shadows = fn_info["full_shadows"]

    # 6. A/B feature
    setup.ab_active_in_log = (debug_ab_count > 0 or len(ab_frames) > 0)
    if setup.ab_active_in_log:
        setup.ab_feature = fn_info["ab_feature"] or "active (unnamed)"
    else:
        setup.ab_feature = fn_info["ab_feature"]
        if fn_info["ab_feature"]:
            setup.disagreements.append(
                f"A/B: filename has `ab-{fn_info['ab_feature']}`, but no `debug-ab:` / `ab frame` lines found in log"
            )

    # 7. Debug switches that alter performance
    if bda_capture_count > 0:
        setup.debug_flags.append(f"bda-capture ({bda_capture_count} lines)")
    for tag, cnt in sorted(dispatch_dump_counts.items()):
        setup.debug_flags.append(f"{tag} ({cnt} lines)")
    for dt in fn_info["debug_tokens"]:
        setup.debug_flags.append(f"filename switch `{dt}`")
    if crash.device_fault_lines and not crash.crashed:
        setup.debug_flags.append(f"device-fault diagnostics ({len(crash.device_fault_lines)} lines)")

    # -----------------------------------------------------------------------
    # Window classification & fight summary
    # -----------------------------------------------------------------------
    classify_windows(windows)
    summary = summarize_fight(windows)

    # Fight line span (from end of last pre-fight window to end of log)
    fight_start_line: int | None = None
    if summary.fight_windows:
        first_fight_idx = summary.fight_windows[0].index - 1  # 0-based
        if first_fight_idx > 0:
            fight_start_line = windows[first_fight_idx - 1].line_no
        else:
            fight_start_line = 1

    # Aggregate fight shader compiles from fight windows
    for w in summary.fight_windows:
        engine.fight_shader_compiles_n += w.shader_compile_n
        engine.fight_shader_compiles_ms += w.shader_compile_ms
        if w.shaders is not None:
            engine.fight_workload_shaders += w.shaders
        if w.pipelines is not None:
            engine.fight_workload_pipelines += w.pipelines

    # Aggregate hitches (total + fight)
    engine.hitches_total = len(hitches)
    for line_no, frame_num, took_ms, causes in hitches:
        if took_ms > engine.worst_hitch_ms:
            engine.worst_hitch_ms = took_ms
            engine.worst_hitch_frame = frame_num
        is_fight_hitch = (fight_start_line is not None and line_no >= fight_start_line)
        if is_fight_hitch:
            engine.hitches_fight += 1
            if took_ms > engine.worst_fight_hitch_ms:
                engine.worst_fight_hitch_ms = took_ms
                engine.worst_fight_hitch_frame = frame_num

        # Track cause words (only causes with >0ms or MiB>0, and track dominant ms cause)
        best_ms_cause: str | None = None
        best_ms_val = -1.0
        for cname, cval, cunit in causes:
            if cval > 0:
                engine.hitch_causes[cname] += 1
            if cunit == "ms" and cval > best_ms_val:
                best_ms_val = cval
                best_ms_cause = cname
        if best_ms_cause is not None:
            engine.hitch_dominant_causes[best_ms_cause] += 1

    # -----------------------------------------------------------------------
    # A/B analysis
    # -----------------------------------------------------------------------
    ab_result = analyze_ab(
        ab_frames=ab_frames,
        debug_ab_count=debug_ab_count,
        feature_name=setup.ab_feature or "unknown",
        fight_start_line=fight_start_line,
    )

    # -----------------------------------------------------------------------
    # Symbolize crash stacks if --exe and --symbolizer provided
    # -----------------------------------------------------------------------
    if crash.crashed and exe_path and symbolizer_path:
        all_addrs = [a for blk in crash.blocks for a in blk.raw_addresses]
        sym_map = symbolize_addresses(all_addrs, exe_path, symbolizer_path)
        for blk in crash.blocks:
            blk.symbolized_frames = [(a, sym_map.get(a, "??")) for a in blk.raw_addresses]

    return ParsedLog(
        path=path_str,
        setup=setup,
        windows=windows,
        summary=summary,
        ab=ab_result,
        engine=engine,
        crash=crash,
    )


# ---------------------------------------------------------------------------
# Formatting helpers
# ---------------------------------------------------------------------------

def _fmt(val: float | None, fmt_str: str = ".1f", suffix: str = "") -> str:
    if val is None or (isinstance(val, float) and math.isnan(val)):
        return "-"
    return f"{val:{fmt_str}}{suffix}"


def _fmt_delta(a: float | None, b: float | None, fmt_str: str = "+.1f", suffix: str = "") -> str:
    if a is None or b is None:
        return "-"
    return f"{(b - a):{fmt_str}}{suffix}"


def _summarize_cheats(cheats: list[str]) -> str:
    if not cheats:
        return "none"
    dlss_upsample = sum(1 for c in cheats if c.startswith("DLSS: temporal upsample"))
    pace_v3 = sum(1 for c in cheats if c.startswith("Pace v3:"))
    skins = sum(1 for c in cheats if c.startswith("Unlock all skins"))
    film = sum(1 for c in cheats if c.startswith("No film effects:"))
    skip = sum(1 for c in cheats if c.startswith("Skip intro logos:"))

    highlights: list[str] = []
    for c in cheats:
        if (
            c.startswith("DLSS: temporal upsample")
            or c.startswith("Pace v3:")
            or c.startswith("Unlock all skins")
            or c.startswith("No film effects:")
            or c.startswith("Skip intro logos:")
        ):
            continue
        highlights.append(c)

    groups: list[str] = []
    if any("Output 2560x1440" in c for c in highlights):
        groups.append("Output 2560x1440 (native 1440p)")
    if dlss_upsample:
        groups.append(f"DLSS temporal upsample x{dlss_upsample} + quality/upscaler")
    if pace_v3:
        groups.append(f"Pace v3 x{pace_v3}")
    if any("Render scale" in c for c in highlights):
        groups.append("Render scale (fixed) + Dynamic res off")
    if skins:
        groups.append(f"Unlock fighters/skins x{skins + 1}")
    if film:
        groups.append(f"No DoF/motion blur/grain/film effects")
    if skip:
        groups.append("Skip intro logos")
    return f"{len(cheats)} applied ({'; '.join(groups)})" if groups else f"{len(cheats)} applied"


# ---------------------------------------------------------------------------
# Markdown rendering: single run
# ---------------------------------------------------------------------------

def render_report(parsed: ParsedLog) -> str:
    s = parsed.setup
    sm = parsed.summary
    eng = parsed.engine
    cr = parsed.crash
    lines: list[str] = []

    lines.append(f"# Fight Report: `{s.filename}`")
    lines.append("")

    # Flags banner if not clean or crashed
    if not s.is_clean:
        lines.append(
            f"> **WARNING (Not a clean measurement):** Debug/capture active: {', '.join(s.debug_flags)}."
        )
        lines.append("")
    if s.disagreements:
        for d in s.disagreements:
            lines.append(f"> **Setup disagreement:** {d}")
        lines.append("")

    # 1. Run Setup
    lines.append("## 1. Run Setup")
    lines.append("")
    lines.append("| Setting | Value |")
    lines.append("| --- | --- |")
    lines.append(f"| Mode | **{s.mode}** |")
    lines.append(f"| Resolution | render **{s.render_res}** -> output **{s.output_res}** |")
    lines.append(f"| Upscaler | {s.upscaler} |")
    lines.append(f"| GPU zones | **{'ON' if s.gpu_zones else 'OFF'}**" + (" *(lowers fps)*" if s.gpu_zones else "") + " |")
    lines.append(f"| Crowd / Shadows | crowd **{'ON' if s.crowd else 'OFF'}**, full shadows **{'ON' if s.full_shadows else 'OFF'}** |")
    if s.shader_replaces:
        rep_str = ", ".join(f"`{h}` (`{t}`)" for h, t in s.shader_replaces)
        lines.append(f"| Shader replacements ({len(s.shader_replaces)}) | {rep_str} |")
    else:
        lines.append("| Shader replacements | none |")
    lines.append(f"| Patches | {_summarize_cheats(s.cheats)} |")
    if s.ab_feature:
        ab_status = "active" if s.ab_active_in_log else "in filename only (inactive in log)"
        lines.append(f"| A/B feature | `{s.ab_feature}` ({ab_status}) |")
    else:
        lines.append("| A/B feature | none |")
    lines.append(f"| Debug switches | {', '.join(s.debug_flags) if s.debug_flags else 'none (clean)'} |")
    lines.append("")

    # 2. Performance (30 s windows + fight summary)
    lines.append("## 2. Performance (30 s Windows)")
    lines.append("")
    if not parsed.windows:
        lines.append("*No `drain-stats:` windows found in this log (truncated or exited before 30 s).*")
        lines.append("")
    else:
        used_ids = [f"W{w.index}" for w in sm.fight_windows]
        lines.append(
            f"**Fight-window rule:** Exclude menu (`fps >= 70`, `gpu-busy < 10 ms/f`, or `draws/f < 500`) "
            f"and loading/transition (`pipelines >= 200`, `draws/f < 1800`, or first post-menu window with "
            f"`gpu-busy < 85%` of remaining median). "
            f"**Used ({len(used_ids)}/{sm.total_windows}):** {', '.join(used_ids) if used_ids else 'none'}."
        )
        lines.append("")

        if sm.fight_windows:
            lines.append("### Fight Summary")
            lines.append("")
            lines.append("| Metric | Fight Value |")
            lines.append("| --- | --- |")
            lines.append(
                f"| FPS (mean / range) | **{sm.fps_mean:.1f}** ({sm.fps_min:.1f}–{sm.fps_max:.1f}) |"
            )
            lines.append(
                f"| Frame time p50 / p95 / p99 / worst max | "
                f"{_fmt(sm.p50_median, '.0f', ' ms')} / {_fmt(sm.p95_median, '.0f', ' ms')} / "
                f"{_fmt(sm.p99_median, '.0f', ' ms')} / {_fmt(sm.max_ms_worst, '.0f', ' ms')} |"
            )
            lines.append(
                f"| GPU busy / gap (ms/frame) | **{sm.gpu_busy_mean:.2f}** ({sm.gpu_busy_min:.2f}–{sm.gpu_busy_max:.2f}) / {sm.gpu_gap_mean:.2f} |"
            )
            lines.append(
                f"| Submits/f / Full drains/f / Readback (MiB/30s) | "
                f"{sm.submits_per_f_mean:.1f} / {sm.full_drains_per_f_mean:.2f} / {sm.readback_mib_mean:.1f} |"
            )
            if sm.draws_per_f_mean is not None or sm.dispatches_per_f_mean is not None:
                lines.append(
                    f"| Draws/f / Dispatches/f | "
                    f"{_fmt(sm.draws_per_f_mean, '.0f')} / {_fmt(sm.dispatches_per_f_mean, '.0f')} |"
                )
            lines.append("")
        else:
            lines.append("*No fight windows detected (only menu/transition windows present).*")
            lines.append("")

        has_workload = any(w.draws_per_f is not None for w in parsed.windows)
        if has_workload:
            lines.append(
                "| Win | Class | FPS | p50/p95/p99/max (ms) | GPU busy/gap (ms/f) | Submits/f | RB (MiB) | Drains | Draws/Disp |"
            )
            lines.append("| --- | --- | ---: | --- | --- | ---: | ---: | ---: | --- |")
        else:
            lines.append(
                "| Win | Class | FPS | p50/p95/p99/max (ms) | GPU busy/gap (ms/f) | Submits/f | RB (MiB) | Drains |"
            )
            lines.append("| --- | --- | ---: | --- | --- | ---: | ---: | ---: |")

        for w in parsed.windows:
            tag = "**fight**" if w.classification == "fight" else w.classification
            ft_str = (
                f"{w.p50_ms:.0f}/{w.p95_ms:.0f}/{w.p99_ms:.0f}/{w.max_ms:.0f}"
                if w.p50_ms is not None
                else "-"
            )
            sub_f = w.submits_per_f if w.submits_per_f is not None else (w.submit_n / w.frames if w.frames else 0.0)
            base_row = (
                f"| W{w.index} | {tag} | {w.fps:.1f} | {ft_str} | "
                f"{w.gpu_busy_ms_f:.2f}/{w.gpu_gap_ms_f:.2f} | {sub_f:.1f} | "
                f"{w.readback_mib:.1f} | {w.full_drain_n} |"
            )
            if has_workload:
                dd = f"{w.draws_per_f}/{w.dispatches_per_f}" if w.draws_per_f is not None else "-"
                lines.append(f"{base_row} {dd} |")
            else:
                lines.append(base_row)
        lines.append("")

    # 3. A/B Results
    if parsed.ab is not None:
        ab = parsed.ab
        lines.append(f"## 3. A/B Results (`{ab.feature}`)")
        lines.append("")
        lines.append(
            f"*{ab.note} (Note: per-segment `gpu-busy` is only logged at 30 s `drain-stats:` boundaries, not per 10 s A/B toggle.)*"
        )
        lines.append("")
        lines.append("| Metric | ON | OFF | Delta (ON - OFF) |")
        lines.append("| --- | ---: | ---: | ---: |")
        lines.append(f"| FPS | **{ab.on_fps:.2f}** | {ab.off_fps:.2f} | {ab.on_fps - ab.off_fps:+.2f} |")
        lines.append(f"| p50 (ms) | {ab.on_p50_ms:.1f} | {ab.off_p50_ms:.1f} | {ab.on_p50_ms - ab.off_p50_ms:+.1f} |")
        lines.append(f"| p95 (ms) | {ab.on_p95_ms:.1f} | {ab.off_p95_ms:.1f} | {ab.on_p95_ms - ab.off_p95_ms:+.1f} |")
        lines.append(
            f"| Pairwise wins / median / mean delta | "
            f"**ON won {ab.on_wins}/{len(ab.pairs)}** | median **{ab.median_delta_fps:+.2f} fps** | mean **{ab.mean_delta_fps:+.2f} fps** |"
        )
        lines.append("")

    # 4. Engine Stats
    sec_num = 4 if parsed.ab is not None else 3
    lines.append(f"## {sec_num}. Engine Stats")
    lines.append("")
    if eng.compute_chain_pct is not None:
        lines.append(
            f"- **Compute chain:** **{eng.compute_chain_pct:.1f}%** without barriers "
            f"({eng.compute_chain_no_barrier:,} / {eng.compute_chain_total:,}; "
            f"{eng.compute_chain_ended_render:,} ended rendering)"
        )
    else:
        lines.append("- **Compute chain:** no data")

    if eng.chain_deps_totals or eng.chain_flush_totals:
        cf_parts = ", ".join(f"{k}={v:,}" for k, v in eng.chain_flush_totals.most_common(6) if v > 0)
        cd_parts = ", ".join(f"{k}={v:,}" for k, v in eng.chain_deps_totals.most_common(6) if v > 0)
        lines.append(f"- **Chain-flush (5 s sum):** {cf_parts or 'all zero'}")
        lines.append(f"- **Chain-deps (5 s sum):** {cd_parts or 'all zero'}")

    if eng.defer_reads_samples > 0:
        lines.append(
            f"- **Defer-reads ({eng.defer_reads_samples}x 10 s):** checks={eng.defer_reads_checks:,}, "
            f"deferred={eng.defer_reads_deferred:,}, flushes={eng.defer_reads_flushes:,}, "
            f"fallback={eng.defer_reads_fallback_n:,} ({eng.defer_reads_fallback_ms:.1f} ms), "
            f"max sites={eng.defer_reads_max_sites}"
        )

    if eng.hitches_total > 0:
        top_dom = ", ".join(f"`{k}` ({v})" for k, v in eng.hitch_dominant_causes.most_common(4))
        fight_hitch_str = (
            f"{eng.hitches_fight} in fight (worst {eng.worst_fight_hitch_ms:.0f} ms @ frame {eng.worst_fight_hitch_frame})"
            if eng.hitches_fight > 0
            else "0 in fight"
        )
        lines.append(
            f"- **Hitches:** {eng.hitches_total} total (worst {eng.worst_hitch_ms:.0f} ms @ frame {eng.worst_hitch_frame}), "
            f"{fight_hitch_str}; top dominant causes: {top_dom or 'none'}"
        )
    else:
        lines.append("- **Hitches:** 0")

    lines.append(
        f"- **Fight shader compiles:** {eng.fight_shader_compiles_n} logged in drain-stats "
        f"({eng.fight_shader_compiles_ms:.1f} ms); workload shaders={eng.fight_workload_shaders}, "
        f"pipelines={eng.fight_workload_pipelines}"
    )
    lines.append("")

    # 5. Crash Section (only if crashed or device-fault present)
    if cr.crashed or cr.device_fault_lines:
        sec_num += 1
        lines.append(f"## {sec_num}. Crash")
        lines.append("")
        if cr.device_fault_lines:
            lines.append("**Device fault:**")
            for df in cr.device_fault_lines:
                lines.append(f"- `{df}`")
            lines.append("")
        for bi, blk in enumerate(cr.blocks, start=1):
            hdr = f"### Fatal Error #{bi}" if len(cr.blocks) > 1 else "### Fatal Error"
            lines.append(hdr)
            lines.append("")
            if blk.build:
                lines.append(f"- **Build:** `{blk.build}`")
            lines.append(f"- **Location:** `{blk.file_line or 'unknown'}`")
            lines.append(f"- **Message:** `{blk.message}`")
            if blk.symbolized_frames:
                lines.append("- **Stack (symbolized):**")
                for addr, sym in blk.symbolized_frames:
                    lines.append(f"  - `{addr}` `{sym}`")
            elif blk.raw_addresses:
                lines.append(f"- **Stack (raw):** `{' '.join(blk.raw_addresses)}`")
            lines.append("")

    return "\n".join(lines).rstrip() + "\n"


# ---------------------------------------------------------------------------
# Markdown rendering: --vs comparison
# ---------------------------------------------------------------------------

def render_comparison(a: ParsedLog, b: ParsedLog) -> str:
    sa, sb = a.setup, b.setup
    sma, smb = a.summary, b.summary
    ea, eb = a.engine, b.engine
    lines: list[str] = []

    lines.append(f"# Fight Comparison: `{sa.filename}` vs `{sb.filename}`")
    lines.append("")

    # Comparability warnings
    warnings: list[str] = []
    if sa.mode != sb.mode:
        warnings.append(f"Mode differs: A=`{sa.mode}` vs B=`{sb.mode}`.")
    if sa.output_res != sb.output_res or sa.render_res != sb.render_res:
        warnings.append(
            f"Resolution differs: A=`{sa.render_res}->{sa.output_res}` vs B=`{sb.render_res}->{sb.output_res}`."
        )
    if sa.upscaler != sb.upscaler:
        warnings.append(f"Upscaler differs: A=`{sa.upscaler}` vs B=`{sb.upscaler}`.")
    if sa.gpu_zones != sb.gpu_zones:
        warnings.append(
            f"GPU zones differ: A=`{'ON' if sa.gpu_zones else 'OFF'}` vs B=`{'ON' if sb.gpu_zones else 'OFF'}` "
            "(zones ON lowers fps)."
        )
    if sa.crowd != sb.crowd or sa.full_shadows != sb.full_shadows:
        warnings.append(
            f"Scene settings differ: A=(crowd={sa.crowd}, fullshadows={sa.full_shadows}) "
            f"vs B=(crowd={sb.crowd}, fullshadows={sb.full_shadows})."
        )
    if not sa.is_clean:
        warnings.append(f"Run A is not a clean measurement: {', '.join(sa.debug_flags)}.")
    if not sb.is_clean:
        warnings.append(f"Run B is not a clean measurement: {', '.join(sb.debug_flags)}.")
    if bool(sa.ab_active_in_log) != bool(sb.ab_active_in_log):
        warnings.append(
            f"A/B active on one side only: A=`{sa.ab_feature or 'none'}` vs B=`{sb.ab_feature or 'none'}`."
        )
    if a.crash.crashed or b.crash.crashed:
        warnings.append(
            f"Crash: A=`{'YES' if a.crash.crashed else 'no'}`, B=`{'YES' if b.crash.crashed else 'no'}`."
        )

    if warnings:
        lines.append("## Comparability Warnings")
        lines.append("")
        for w in warnings:
            lines.append(f"- **WARNING:** {w}")
        lines.append("")

    # Side-by-side table
    lines.append("## Side-by-Side Summary (Delta = B - A)")
    lines.append("")
    lines.append("| Metric | Run A | Run B | Delta (B - A) |")
    lines.append("| --- | --- | --- | --- |")
    lines.append(f"| Log | `{sa.filename}` | `{sb.filename}` | - |")
    lines.append(f"| Mode / Upscaler | {sa.mode} / {sa.upscaler} | {sb.mode} / {sb.upscaler} | - |")
    lines.append(f"| Render -> Output | {sa.render_res} -> {sa.output_res} | {sb.render_res} -> {sb.output_res} | - |")
    lines.append(f"| GPU zones | {'ON' if sa.gpu_zones else 'OFF'} | {'ON' if sb.gpu_zones else 'OFF'} | - |")
    lines.append(f"| Clean run | {'yes' if sa.is_clean else 'NO'} | {'yes' if sb.is_clean else 'NO'} | - |")
    lines.append(
        f"| Fight windows | {len(sma.fight_windows)}/{sma.total_windows} | {len(smb.fight_windows)}/{smb.total_windows} | - |"
    )
    lines.append(
        f"| Fight FPS (mean) | {_fmt(sma.fps_mean)} | {_fmt(smb.fps_mean)} | **{_fmt_delta(sma.fps_mean, smb.fps_mean)}** |"
    )
    lines.append(
        f"| Fight FPS (range) | {_fmt(sma.fps_min)}–{_fmt(sma.fps_max)} | {_fmt(smb.fps_min)}–{_fmt(smb.fps_max)} | - |"
    )
    lines.append(
        f"| Frame p50 (ms) | {_fmt(sma.p50_median, '.0f')} | {_fmt(smb.p50_median, '.0f')} | {_fmt_delta(sma.p50_median, smb.p50_median, '+.1f')} |"
    )
    lines.append(
        f"| Frame p95 (ms) | {_fmt(sma.p95_median, '.0f')} | {_fmt(smb.p95_median, '.0f')} | {_fmt_delta(sma.p95_median, smb.p95_median, '+.1f')} |"
    )
    lines.append(
        f"| Frame p99 (ms) | {_fmt(sma.p99_median, '.0f')} | {_fmt(smb.p99_median, '.0f')} | {_fmt_delta(sma.p99_median, smb.p99_median, '+.1f')} |"
    )
    lines.append(
        f"| GPU busy (ms/f) | {_fmt(sma.gpu_busy_mean, '.2f')} | {_fmt(smb.gpu_busy_mean, '.2f')} | {_fmt_delta(sma.gpu_busy_mean, smb.gpu_busy_mean, '+.2f')} |"
    )
    lines.append(
        f"| GPU gap (ms/f) | {_fmt(sma.gpu_gap_mean, '.2f')} | {_fmt(smb.gpu_gap_mean, '.2f')} | {_fmt_delta(sma.gpu_gap_mean, smb.gpu_gap_mean, '+.2f')} |"
    )
    lines.append(
        f"| Submits / frame | {_fmt(sma.submits_per_f_mean, '.1f')} | {_fmt(smb.submits_per_f_mean, '.1f')} | {_fmt_delta(sma.submits_per_f_mean, smb.submits_per_f_mean, '+.1f')} |"
    )
    lines.append(
        f"| Readback (MiB/30s) | {_fmt(sma.readback_mib_mean, '.1f')} | {_fmt(smb.readback_mib_mean, '.1f')} | {_fmt_delta(sma.readback_mib_mean, smb.readback_mib_mean, '+.1f')} |"
    )
    lines.append(
        f"| Full drains / frame | {_fmt(sma.full_drains_per_f_mean, '.2f')} | {_fmt(smb.full_drains_per_f_mean, '.2f')} | {_fmt_delta(sma.full_drains_per_f_mean, smb.full_drains_per_f_mean, '+.2f')} |"
    )
    lines.append(
        f"| Draws / frame | {_fmt(sma.draws_per_f_mean, '.0f')} | {_fmt(smb.draws_per_f_mean, '.0f')} | {_fmt_delta(sma.draws_per_f_mean, smb.draws_per_f_mean, '+.0f')} |"
    )
    lines.append(
        f"| Dispatches / frame | {_fmt(sma.dispatches_per_f_mean, '.0f')} | {_fmt(smb.dispatches_per_f_mean, '.0f')} | {_fmt_delta(sma.dispatches_per_f_mean, smb.dispatches_per_f_mean, '+.0f')} |"
    )
    lines.append(
        f"| Compute chain (%) | {_fmt(ea.compute_chain_pct, '.1f', '%')} | {_fmt(eb.compute_chain_pct, '.1f', '%')} | {_fmt_delta(ea.compute_chain_pct, eb.compute_chain_pct, '+.1f', ' pp')} |"
    )
    lines.append(
        f"| Hitches (total / fight) | {ea.hitches_total} / {ea.hitches_fight} | {eb.hitches_total} / {eb.hitches_fight} | {eb.hitches_fight - ea.hitches_fight:+d} (fight) |"
    )
    lines.append(
        f"| Crash | {'YES (' + (a.crash.blocks[-1].file_line or '?') + ')' if a.crash.crashed else 'no'} "
        f"| {'YES (' + (b.crash.blocks[-1].file_line or '?') + ')' if b.crash.crashed else 'no'} | - |"
    )
    lines.append("")
    return "\n".join(lines).rstrip() + "\n"


# ---------------------------------------------------------------------------
# CSV history table (--table)
# ---------------------------------------------------------------------------

CSV_COLUMNS = [
    "log",
    "mode",
    "output_res",
    "render_res",
    "upscaler",
    "gpu_zones",
    "crowd",
    "full_shadows",
    "shader_replaces",
    "ab_feature",
    "clean_run",
    "debug_flags",
    "fight_windows",
    "total_windows",
    "fps_mean",
    "fps_min",
    "fps_max",
    "p50_ms",
    "p95_ms",
    "p99_ms",
    "gpu_busy_ms",
    "gpu_gap_ms",
    "submits_per_f",
    "readback_mib",
    "full_drains_per_f",
    "draws_per_f",
    "dispatches_per_f",
    "compute_chain_pct",
    "hitches_total",
    "hitches_fight",
    "worst_hitch_ms",
    "fight_shader_compiles",
    "crashed",
    "crash_location",
    "ab_on_fps",
    "ab_off_fps",
    "ab_on_wins",
    "ab_pairs",
    "ab_median_delta_fps",
    "ab_mean_delta_fps",
]


def _to_csv_row(parsed: ParsedLog) -> dict[str, str]:
    s = parsed.setup
    sm = parsed.summary
    eng = parsed.engine
    ab = parsed.ab
    cr = parsed.crash

    def _r(val: float | None, digits: int = 2) -> str:
        return "" if val is None else f"{val:.{digits}f}"

    return {
        "log": s.filename,
        "mode": s.mode,
        "output_res": s.output_res,
        "render_res": s.render_res,
        "upscaler": s.upscaler,
        "gpu_zones": "on" if s.gpu_zones else "off",
        "crowd": "on" if s.crowd else "off",
        "full_shadows": "on" if s.full_shadows else "off",
        "shader_replaces": str(len(s.shader_replaces)),
        "ab_feature": s.ab_feature or "",
        "clean_run": "yes" if s.is_clean else "no",
        "debug_flags": "; ".join(s.debug_flags),
        "fight_windows": str(len(sm.fight_windows)),
        "total_windows": str(sm.total_windows),
        "fps_mean": _r(sm.fps_mean, 2),
        "fps_min": _r(sm.fps_min, 2),
        "fps_max": _r(sm.fps_max, 2),
        "p50_ms": _r(sm.p50_median, 1),
        "p95_ms": _r(sm.p95_median, 1),
        "p99_ms": _r(sm.p99_median, 1),
        "gpu_busy_ms": _r(sm.gpu_busy_mean, 2),
        "gpu_gap_ms": _r(sm.gpu_gap_mean, 2),
        "submits_per_f": _r(sm.submits_per_f_mean, 2),
        "readback_mib": _r(sm.readback_mib_mean, 1),
        "full_drains_per_f": _r(sm.full_drains_per_f_mean, 3),
        "draws_per_f": _r(sm.draws_per_f_mean, 0),
        "dispatches_per_f": _r(sm.dispatches_per_f_mean, 0),
        "compute_chain_pct": _r(eng.compute_chain_pct, 1),
        "hitches_total": str(eng.hitches_total),
        "hitches_fight": str(eng.hitches_fight),
        "worst_hitch_ms": _r(eng.worst_hitch_ms, 0) if eng.hitches_total else "",
        "fight_shader_compiles": str(eng.fight_shader_compiles_n),
        "crashed": "yes" if cr.crashed else "no",
        "crash_location": (cr.blocks[-1].file_line or "") if cr.crashed and cr.blocks else "",
        "ab_on_fps": _r(ab.on_fps, 2) if ab else "",
        "ab_off_fps": _r(ab.off_fps, 2) if ab else "",
        "ab_on_wins": str(ab.on_wins) if ab else "",
        "ab_pairs": str(len(ab.pairs)) if ab else "",
        "ab_median_delta_fps": _r(ab.median_delta_fps, 2) if ab else "",
        "ab_mean_delta_fps": _r(ab.mean_delta_fps, 2) if ab else "",
    }


def update_csv_table(csv_path: str | Path, runs: list[ParsedLog]) -> None:
    p = Path(csv_path)
    existing: dict[str, dict[str, str]] = {}
    order: list[str] = []

    if p.exists():
        with p.open("r", encoding="utf-8", newline="") as fh:
            reader = csv.DictReader(fh)
            for row in reader:
                key = row.get("log", "")
                if key:
                    if key not in existing:
                        order.append(key)
                    existing[key] = row

    for run in runs:
        row = _to_csv_row(run)
        key = row["log"]
        if key not in existing:
            order.append(key)
        existing[key] = row

    if p.parent and not p.parent.exists():
        p.parent.mkdir(parents=True, exist_ok=True)

    with p.open("w", encoding="utf-8", newline="") as fh:
        writer = csv.DictWriter(fh, fieldnames=CSV_COLUMNS, extrasaction="ignore")
        writer.writeheader()
        for key in order:
            writer.writerow(existing[key])


# ---------------------------------------------------------------------------
# CLI entry point
# ---------------------------------------------------------------------------

def build_arg_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="Turn a KytyPS5 UFC 6 fight log into a standard Markdown report."
    )
    ap.add_argument("log", help="Path to the fight log file.")
    ap.add_argument("--vs", dest="vs_log", default=None, help="Second log for side-by-side comparison.")
    ap.add_argument("--table", dest="table_csv", default=None, help="CSV file to append/update with run summary.")
    ap.add_argument("--exe", dest="exe_path", default=None, help="Emulator executable for stack symbolization.")
    ap.add_argument(
        "--symbolizer",
        dest="symbolizer_path",
        default=None,
        help="Path to llvm-symbolizer executable.",
    )
    return ap


def main(argv: list[str] | None = None) -> int:
    ap = build_arg_parser()
    args = ap.parse_args(argv)

    parsed_a = parse_log(args.log, exe_path=args.exe_path, symbolizer_path=args.symbolizer_path)
    if args.vs_log:
        parsed_b = parse_log(args.vs_log, exe_path=args.exe_path, symbolizer_path=args.symbolizer_path)
        output = render_comparison(parsed_a, parsed_b)
        if args.table_csv:
            update_csv_table(args.table_csv, [parsed_a, parsed_b])
    else:
        output = render_report(parsed_a)
        if args.table_csv:
            update_csv_table(args.table_csv, [parsed_a])

    sys.stdout.write(output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())