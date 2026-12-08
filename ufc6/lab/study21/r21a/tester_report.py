#!/usr/bin/env python3
"""
tester_report.py — Privacy-safe Discord summary generator for KytyPS5 (UFC 6 / cloud-21a) logs.

Usage:
    python3 tester_report.py path/to/kyty.log
    python3 tester_report.py < path/to/kyty.log

Stdlib only. Strips local file paths and OS user names before printing.
"""

from __future__ import annotations

import argparse
import re
import statistics
import sys
from collections import Counter, defaultdict
from pathlib import Path
from typing import Iterable

# Scrub Windows/POSIX user paths and UNC paths so Discord pastes never leak usernames or directories.
_PATH_PATTERNS = [
    re.compile(r"[A-Za-z]:\\Users\\[^\\\s\"']+\\[^\s\"']*"),
    re.compile(r"[A-Za-z]:\\(?:[^\s\"'\\]+\\)+[^\s\"']*"),
    re.compile(r"\\\\[^\s\"'\\]+\\[^\s\"']*"),
    re.compile(r"/(?:Users|home)/[^/\s\"']+/[^\s\"']*"),
    re.compile(r"/(?:mnt|opt|var|tmp|srv|Volumes)/[^\s\"']*"),
]

_PORTABILITY_RE = re.compile(
    r"portability:\s+"
    r"vendor=(?P<vendor>[^\s]+)\s+"
    r'device="(?P<device>[^"]+)"\s+'
    r'driver="(?P<driver>[^"]+)"\s+\((?P<driver_hex>0x[0-9a-fA-F]+)\)\s+'
    r"cpu_cores=(?P<cpu_cores>\d+)\s+"
    r"subgroup=(?P<subgroup>[^\s]+)\s+"
    r"rebar=(?P<rebar>\d+)\s+"
    r"force=(?P<force>\d+)\s+"
    r"gated=\[(?P<gated>[^\]]*)\]\s+"
    r"replacements=(?P<replacements>[^\s]+)"
)

_FALLBACK_DEVICE_RE = re.compile(r"(?:Select device|Vulkan device):\s*(.+)")
_FALLBACK_SUBGROUP_RE = re.compile(r"Vulkan subgroup:\s*(.+)")

# Replacement lines (both legacy and new exact/iface/skipped formats).
_REPLACE_HIT_RE = re.compile(
    r"shader-replace:\s+(?P<hash>[0-9a-fA-F]{16})\s+translation\s+(?P<trans>[0-9a-fA-F]{16})"
    r"(?:\s+\((?P<kind>exact|iface)\))?\s*->"
)
_REPLACE_MISS_RE = re.compile(
    r"shader-replace:\s+(?P<hash>[0-9a-fA-F]{16})\s+kept:\s+no valid replacement"
)
_REPLACE_SKIP_RE = re.compile(
    r"shader-replace:\s+(?P<hash>[0-9a-fA-F]{16})\s+skipped\s+\((?P<kind>[^)]+)\):\s*(?P<reason>.+)"
)

# Timestamp prefix formats commonly seen in Kyty logs: [12.345], [00:01:23.456], 123.4s, t=123.4
_TS_HMS_RE = re.compile(r"(?:\[)?(?P<h>\d{2}):(?P<m>\d{2}):(?P<s>\d{2}(?:\.\d+)?)(?:\])?")
_TS_SEC_RE = re.compile(r"(?:^\[|\bt=)(?P<sec>\d+(?:\.\d+)?)\s*(?:s\b|\])")

# FPS / workload / drain-stats patterns:
#   e.g. "workload: ... 48.2 fps ..." or "drain-stats 5s: ... fps=47.5" or "48.2 fps (20.7 ms)"
_WORKLOAD_HINT_RE = re.compile(r"\b(?:workload|drain[-_ ]?stats|frame|present)\b", re.IGNORECASE)
_FPS_VAL_RE = re.compile(
    r"(?:\bfps\s*[:=]\s*(?P<fps1>\d+(?:\.\d+)?))|(?:\b(?P<fps2>\d+(?:\.\d+)?)\s*fps\b)",
    re.IGNORECASE,
)
_WINDOW_SEC_RE = re.compile(r"\b(?P<dt>\d+(?:\.\d+)?)\s*s\s*:")
# Kyty drain-stats window: "drain-stats: 30.0s frames=3100 (103.3/s) ..."
_DRAIN_RATE_RE = re.compile(r"drain-stats:\s*(?P<dt>\d+(?:\.\d+)?)s\s+frames=\d+\s+\((?P<fps>\d+(?:\.\d+)?)/s\)")

# Crash / device-lost / fatal error patterns
_CRASH_RE = re.compile(
    r"(?:VK_ERROR_DEVICE_LOST|ErrorDeviceLost|device lost|Display 4101|device fault|"
    r"\[Vulkan\]\[E\]|failed:\s*Error|Could not create|Assertion failed|Unhandled exception|"
    r"Fatal|EXIT:|SIGSEGV|0xC0000005)",
    re.IGNORECASE,
)


def scrub_paths(text: str) -> str:
    out = text.strip()
    for pat in _PATH_PATTERNS:
        out = pat.sub("<path>", out)
    return out


def parse_timestamp_seconds(line: str, first_hms: list[float | None]) -> float | None:
    m = _TS_HMS_RE.search(line)
    if m:
        sec = int(m.group("h")) * 3600 + int(m.group("m")) * 60 + float(m.group("s"))
        if first_hms[0] is None:
            first_hms[0] = sec
        delta = sec - first_hms[0]
        if delta < 0:
            delta += 86400.0
        return delta
    m = _TS_SEC_RE.search(line)
    if m:
        return float(m.group("sec"))
    return None


def analyze_log(lines: Iterable[str]) -> str:
    portability: dict[str, str] | None = None
    fallback_device: str | None = None
    fallback_subgroup: str | None = None

    replace_hits_exact: set[str] = set()
    replace_hits_iface: set[str] = set()
    replace_misses: Counter[str] = Counter()
    replace_skips: Counter[str] = Counter()
    replace_skip_reasons: Counter[str] = Counter()

    # FPS samples grouped into 30 s buckets
    windows: dict[int, list[float]] = defaultdict(list)
    first_hms: list[float | None] = [None]
    inferred_clock = 0.0

    crash_lines: Counter[str] = Counter()
    crash_order: list[str] = []

    for raw_line in lines:
        line = raw_line.rstrip("\r\n")
        if not line:
            continue

        if portability is None:
            mp = _PORTABILITY_RE.search(line)
            if mp:
                portability = mp.groupdict()
                continue

        if fallback_device is None:
            md = _FALLBACK_DEVICE_RE.search(line)
            if md:
                fallback_device = md.group(1).strip()

        if fallback_subgroup is None:
            ms = _FALLBACK_SUBGROUP_RE.search(line)
            if ms:
                fallback_subgroup = ms.group(1).strip()

        mh = _REPLACE_HIT_RE.search(line)
        if mh:
            kind = mh.group("kind") or "exact"
            if kind == "iface":
                replace_hits_iface.add(mh.group("hash").lower())
            else:
                replace_hits_exact.add(mh.group("hash").lower())
            continue

        mm = _REPLACE_MISS_RE.search(line)
        if mm:
            replace_misses[mm.group("hash").lower()] += 1
            continue

        msk = _REPLACE_SKIP_RE.search(line)
        if msk:
            replace_skips[msk.group("hash").lower()] += 1
            replace_skip_reasons[scrub_paths(msk.group("reason"))] += 1
            continue

        mdr = _DRAIN_RATE_RE.search(line)
        if mdr:
            windows[int(inferred_clock // 30.0)].append(float(mdr.group("fps")))
            inferred_clock += float(mdr.group("dt"))
            continue

        if _WORKLOAD_HINT_RE.search(line):
            mf = _FPS_VAL_RE.search(line)
            if mf:
                fps_str = mf.group("fps1") or mf.group("fps2")
                try:
                    fps = float(fps_str)
                except ValueError:
                    fps = -1.0
                if 0.0 < fps < 1000.0:
                    ts = parse_timestamp_seconds(line, first_hms)
                    if ts is None:
                        mw = _WINDOW_SEC_RE.search(line)
                        step = float(mw.group("dt")) if mw else 5.0
                        ts = inferred_clock
                        inferred_clock += step
                    bucket = int(ts // 30.0)
                    windows[bucket].append(fps)

        if _CRASH_RE.search(line):
            clean = scrub_paths(line)
            if len(clean) > 160:
                clean = clean[:157] + "..."
            if clean not in crash_lines:
                crash_order.append(clean)
            crash_lines[clean] += 1

    out: list[str] = []
    out.append("```")
    out.append("KytyPS5 UFC 6 Portability Report")
    if portability:
        out.append(
            f"GPU:          {portability['device']} ({portability['vendor']})"
        )
        out.append(
            f"Driver:       {portability['driver']} ({portability['driver_hex']})"
        )
        out.append(f"CPU threads:  {portability['cpu_cores']}")
        out.append(
            f"Subgroup:     {portability['subgroup']} | ReBAR: {portability['rebar']}"
        )
        out.append(
            f"Portability:  force={portability['force']} | gated=[{portability['gated']}]"
        )
        out.append(f"Replacements: dir={scrub_paths(portability['replacements'])}")
    else:
        out.append(f"GPU:          {fallback_device or 'unknown (no portability: line)'}")
        if fallback_subgroup:
            out.append(f"Subgroup:     {fallback_subgroup}")
        out.append("Portability:  (no portability: line found in log)")

    total_hits = len(replace_hits_exact | replace_hits_iface)
    out.append(
        f"Shaders:      hits={total_hits} (exact={len(replace_hits_exact)}, iface={len(replace_hits_iface)}) "
        f"| misses={len(replace_misses)} | skipped={len(replace_skips)}"
    )
    if replace_skip_reasons:
        top_reasons = ", ".join(
            f"{reason} ({cnt})" for reason, cnt in replace_skip_reasons.most_common(3)
        )
        out.append(f"Skip reasons: {top_reasons}")
    if replace_misses:
        top_misses = ", ".join(h for h, _ in replace_misses.most_common(5))
        out.append(f"Missed hashes:{' '}{top_misses}")

    if windows:
        out.append("FPS (30s windows):")
        all_fps: list[float] = []
        for bucket in sorted(windows):
            vals = windows[bucket]
            all_fps.extend(vals)
            start_s = bucket * 30
            end_s = start_s + 30
            avg = statistics.fmean(vals)
            lo = min(vals)
            hi = max(vals)
            out.append(
                f"  {start_s:4d}-{end_s:4d}s : avg {avg:5.1f} | min {lo:5.1f} | max {hi:5.1f} (n={len(vals)})"
            )
        out.append(
            f"  Overall    : avg {statistics.fmean(all_fps):5.1f} | "
            f"p50 {statistics.median(all_fps):5.1f} | min {min(all_fps):5.1f}"
        )
    else:
        out.append("FPS (30s):    no workload/drain-stats FPS lines found")

    if crash_order:
        out.append(f"Errors/Lost ({sum(crash_lines.values())} total, {len(crash_order)} unique):")
        for msg in crash_order[:8]:
            cnt = crash_lines[msg]
            suffix = f" (x{cnt})" if cnt > 1 else ""
            out.append(f"  - {msg}{suffix}")
        if len(crash_order) > 8:
            out.append(f"  ... +{len(crash_order) - 8} more unique error lines")
    else:
        out.append("Errors/Lost:  none")

    out.append("```")
    return "\n".join(out)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Summarize a KytyPS5 log into a privacy-safe Discord block."
    )
    parser.add_argument(
        "logfile",
        nargs="?",
        help="Path to the KytyPS5 log file (reads stdin if omitted).",
    )
    args = parser.parse_args(argv)

    if args.logfile:
        with Path(args.logfile).open("r", encoding="utf-8", errors="replace") as f:
            report = analyze_log(f)
    else:
        report = analyze_log(sys.stdin)

    print(report)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())