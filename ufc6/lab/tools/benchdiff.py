#!/usr/bin/env python3
"""benchdiff.py - Score shader translator changes by real GPU cost.

Usage:
    python benchdiff.py <bench_before.txt> <bench_after.txt> \
        [--cost zones.txt] [--cost-nsight regimes.txt] [--top 30]
"""

from __future__ import annotations

import argparse
import math
import re
import sys
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Tuple


# --- GA102 (RTX 3090, Compute Capability 8.6) hardware constants ---
GA102_REGS_PER_SM = 65536
GA102_SUBPARTITIONS = 4
GA102_REGS_PER_SUBPARTITION = GA102_REGS_PER_SM // GA102_SUBPARTITIONS  # 16384
GA102_MAX_WARPS_PER_SM = 48
GA102_MAX_WARPS_PER_SUBPARTITION = GA102_MAX_WARPS_PER_SM // GA102_SUBPARTITIONS  # 12
GA102_MAX_CTAS_PER_SM = 16
GA102_WARP_SIZE = 32
GA102_REG_GRANULARITY_PER_THREAD = 8  # 256 regs per warp = 8 regs/thread * 32
# CC 8.6: up to 100 KiB shared memory per SM (L1/shared carveout), 1 KiB reserved per workgroup.
# ponytail: assumes the driver picks the largest carveout; a 64 KiB cap made LDS-heavy shaders look slower.
GA102_MAX_SMEM_PER_SM = 100 * 1024
GA102_SMEM_RESERVED_PER_CTA = 1024
GA102_SMEM_GRANULARITY = 128

# NVIDIA VK_KHR_pipeline_executable_properties Local Memory Size high-word base (0x1000000000 = 2^36)
NV_LMEM_HIGH_BASE = 1 << 36


@dataclass
class DriverStats:
    regs: Optional[int] = None
    binary_size: Optional[int] = None
    stack_size: Optional[int] = None
    local_mem_raw: Optional[int] = None
    shared_mem: Optional[int] = None

    @property
    def local_mem_spill(self) -> Optional[int]:
        """Extract actual per-thread local/spill bytes, masking NVIDIA's 0x1000000000 high-word tag."""
        if self.local_mem_raw is None:
            return None
        if self.local_mem_raw >= (1 << 32) and (self.local_mem_raw & ~0xFFFFFFFF) == NV_LMEM_HIGH_BASE:
            return self.local_mem_raw & 0xFFFFFFFF
        return self.local_mem_raw

    @property
    def total_spill(self) -> Optional[int]:
        lmem = self.local_mem_spill
        if lmem is None and self.stack_size is None:
            return None
        return (lmem or 0) + (self.stack_size or 0)


@dataclass
class BenchRecord:
    rec: int
    shader_hash: str
    stage: str
    wave: int
    lds_mode: str
    transl_ms: float
    emit_ms: float
    insts: int
    blocks: int
    bitcast: int
    phi: int
    select: int
    spirv_xxh3: str
    driver_s: float
    info: str
    lds_info: int = 0
    threads_xyz: Tuple[int, int, int] = (64, 1, 1)
    driver: Optional[DriverStats] = None

    @property
    def threads_per_group(self) -> int:
        x, y, z = self.threads_xyz
        return max(1, x * y * z)

    @property
    def lds_bytes(self) -> int:
        if self.driver is not None and self.driver.shared_mem is not None:
            return self.driver.shared_mem
        return self.lds_info

    @property
    def regs(self) -> Optional[int]:
        return self.driver.regs if self.driver is not None else None

    @property
    def binary_size(self) -> Optional[int]:
        return self.driver.binary_size if self.driver is not None else None

    @property
    def spill_bytes(self) -> Optional[int]:
        return self.driver.total_spill if self.driver is not None else None


@dataclass
class OccupancyResult:
    active_warps: int
    active_ctas: int
    occupancy: float
    limiter: str
    reg_bound: bool


@dataclass
class ZoneCost:
    shader_hash: str
    kind: str
    ms_per_frame: float
    samples: int


@dataclass
class NsightCost:
    prefix8: str
    kind: str
    ms_total: float
    regimes: int
    sm_pct: Optional[float] = None
    regs_pct: Optional[float] = None


@dataclass
class ShaderDiff:
    key: Tuple[str, Optional[int]]
    before: BenchRecord
    after: BenchRecord
    zone_cost: Optional[ZoneCost]
    nsight_cost: Optional[NsightCost]
    occ_before: Optional[OccupancyResult]
    occ_after: Optional[OccupancyResult]
    est_saving_zone_ms: float
    est_saving_nsight_ms: float

    @property
    def spv_changed(self) -> bool:
        return self.before.spirv_xxh3 != self.after.spirv_xxh3

    @property
    def d_regs(self) -> Optional[int]:
        if self.before.regs is None or self.after.regs is None:
            return None
        return self.after.regs - self.before.regs

    @property
    def d_bin(self) -> Optional[int]:
        if self.before.binary_size is None or self.after.binary_size is None:
            return None
        return self.after.binary_size - self.before.binary_size

    @property
    def d_lds(self) -> int:
        return self.after.lds_bytes - self.before.lds_bytes

    @property
    def d_insts(self) -> int:
        return self.after.insts - self.before.insts

    @property
    def d_blocks(self) -> int:
        return self.after.blocks - self.before.blocks

    @property
    def d_spill(self) -> Optional[int]:
        if self.before.spill_bytes is None or self.after.spill_bytes is None:
            return None
        return self.after.spill_bytes - self.before.spill_bytes

    @property
    def has_any_change(self) -> bool:
        return (
            self.spv_changed
            or (self.d_regs is not None and self.d_regs != 0)
            or (self.d_bin is not None and self.d_bin != 0)
            or self.d_lds != 0
            or self.d_insts != 0
            or self.d_blocks != 0
            or (self.d_spill is not None and self.d_spill != 0)
        )

    @property
    def got_worse(self) -> bool:
        if self.d_regs is not None and self.d_regs > 0:
            return True
        if self.d_spill is not None and self.d_spill > 0:
            return True
        if self.occ_before and self.occ_after and self.occ_after.occupancy < self.occ_before.occupancy:
            return True
        if self.d_bin is not None and self.d_bin > 0 and (self.d_regs or 0) >= 0:
            return True
        if self.d_insts > 0 and (self.d_regs or 0) >= 0 and (self.d_bin or 0) >= 0:
            return True
        return False


_DRIVER_STATS_RE = re.compile(r"^\s*driver-stats\s+(.*)$")
_KV_INT_RE = re.compile(r"([A-Za-z][A-Za-z ]*?)=(\d+)")
_REC_RE = re.compile(
    r"^\s*(\d+)\s+([0-9a-fA-F]{16})\s+(\w+)\s+(\d+)\s+(\S+)\s+"
    r"([\d.]+)\s+([\d.]+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+"
    r"([0-9a-fA-F]+)\s+([\d.]+)(?:\s+(.*))?$"
)
_THREADS_RE = re.compile(r"\bthreads=(\d+)x(\d+)x(\d+)\b")
_LDS_INFO_RE = re.compile(r"\blds=(\d+)\b")


def parse_driver_stats(line: str) -> Optional[DriverStats]:
    m = _DRIVER_STATS_RE.match(line)
    if not m:
        return None
    kv: Dict[str, int] = {}
    for km in _KV_INT_RE.finditer(m.group(1)):
        kv[km.group(1).strip()] = int(km.group(2))
    if not kv:
        return None
    return DriverStats(
        regs=kv.get("Register Count"),
        binary_size=kv.get("Binary Size"),
        stack_size=kv.get("Stack Size"),
        local_mem_raw=kv.get("Local Memory Size"),
        shared_mem=kv.get("Shared Memory Size"),
    )


def parse_bench(path: Path) -> Tuple[List[BenchRecord], List[str]]:
    """Parse a shader bench output file. Tolerates CRLF, missing driver-stats, errors, and truncation."""
    text = path.read_text(encoding="utf-8", errors="replace")
    records: List[BenchRecord] = []
    warnings: List[str] = []
    pending_driver: Optional[DriverStats] = None

    for lineno, raw_line in enumerate(text.splitlines(), 1):
        line = raw_line.strip()
        if not line:
            continue

        ds = parse_driver_stats(raw_line)
        if ds is not None:
            if pending_driver is not None:
                warnings.append(f"{path.name}:{lineno}: orphaned driver-stats before previous record")
            pending_driver = ds
            continue

        m = _REC_RE.match(raw_line)
        if m:
            info = (m.group(15) or "").strip()
            tm = _THREADS_RE.search(info)
            threads_xyz = (int(tm.group(1)), int(tm.group(2)), int(tm.group(3))) if tm else (64, 1, 1)
            lm = _LDS_INFO_RE.search(info)
            lds_info = int(lm.group(1)) if lm else 0

            rec = BenchRecord(
                rec=int(m.group(1)),
                shader_hash=m.group(2).lower(),
                stage=m.group(3),
                wave=int(m.group(4)),
                lds_mode=m.group(5),
                transl_ms=float(m.group(6)),
                emit_ms=float(m.group(7)),
                insts=int(m.group(8)),
                blocks=int(m.group(9)),
                bitcast=int(m.group(10)),
                phi=int(m.group(11)),
                select=int(m.group(12)),
                spirv_xxh3=m.group(13).lower(),
                driver_s=float(m.group(14)),
                info=info,
                lds_info=lds_info,
                threads_xyz=threads_xyz,
                driver=pending_driver,
            )
            records.append(rec)
            pending_driver = None
            continue

        # Header / error / diagnostic lines clear pending_driver if it looks like a compile error
        low = line.lower()
        if any(tok in low for tok in ("error", "fail", "exception", "abort", "crash")):
            warnings.append(f"{path.name}:{lineno}: {line[:120]}")
            pending_driver = None

    return records, warnings


_ZONE_RE = re.compile(
    r"gpu-zone\s+(game-draw|game-dispatch-async|game-dispatch)\s+key=([0-9a-fA-F]{16})\s+([\d.]+)ms/frame"
)


def parse_zones(path: Path) -> Dict[str, ZoneCost]:
    """Parse zones file and average ms/frame across drain-stats windows per shader hash."""
    text = path.read_text(encoding="utf-8", errors="replace")
    acc: Dict[str, List[Tuple[str, float]]] = defaultdict(list)
    for line in text.splitlines():
        m = _ZONE_RE.search(line)
        if m:
            kind, key, ms = m.group(1), m.group(2).lower(), float(m.group(3))
            acc[key].append((kind, ms))

    out: Dict[str, ZoneCost] = {}
    for key, vals in acc.items():
        avg_ms = sum(v[1] for v in vals) / len(vals)
        out[key] = ZoneCost(shader_hash=key, kind=vals[0][0], ms_per_frame=avg_ms, samples=len(vals))
    return out


_NSIGHT_ROW_RE = re.compile(
    r"^\s+(dispatch|draw)\s+([0-9a-fA-F]{8})\s+([\d.]+)\s+(\d+)\b(.*)$"
)


def parse_nsight_regimes(path: Path, max_ms: float = 8.0) -> Dict[str, NsightCost]:
    """Parse nsight regimes_*.txt (== top labels by GPU time). Skips spans > max_ms."""
    text = path.read_text(encoding="utf-8", errors="replace")
    in_top_gpu = False
    out: Dict[str, NsightCost] = {}

    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("=="):
            in_top_gpu = stripped.startswith("== top labels by GPU time")
            continue
        if not in_top_gpu:
            continue
        m = _NSIGHT_ROW_RE.match(line)
        if not m:
            continue
        kind, pref, ms, regimes, tail = m.group(1), m.group(2).lower(), float(m.group(3)), int(m.group(4)), m.group(5)
        if ms > max_ms:
            continue
        sm_m = re.search(r"\bSM\s+([\d.]+)", tail)
        regs_m = re.search(r"\bregs\s+([\d.]+)", tail)
        # Keep highest if duplicate prefix appears across dispatch/draw
        if pref not in out or ms > out[pref].ms_total:
            out[pref] = NsightCost(
                prefix8=pref,
                kind=kind,
                ms_total=ms,
                regimes=regimes,
                sm_pct=float(sm_m.group(1)) if sm_m else None,
                regs_pct=float(regs_m.group(1)) if regs_m else None,
            )
    return out


def compute_ga102_occupancy(
    regs: Optional[int],
    threads_per_group: int,
    shared_mem_bytes: int,
) -> Optional[OccupancyResult]:
    """Compute theoretical SM occupancy on NVIDIA RTX 3090 (GA102, CC 8.6)."""
    if regs is None or regs <= 0:
        return None

    warps_per_cta = max(1, math.ceil(threads_per_group / GA102_WARP_SIZE))
    if warps_per_cta > GA102_MAX_WARPS_PER_SM:
        return OccupancyResult(0, 0, 0.0, "warps", False)

    # Register allocation granularity: 256 regs/warp (8 regs/thread) per sub-partition
    eff_regs = min(regs, 255)
    alloc_regs_per_thread = math.ceil(eff_regs / GA102_REG_GRANULARITY_PER_THREAD) * GA102_REG_GRANULARITY_PER_THREAD
    regs_per_warp = alloc_regs_per_thread * GA102_WARP_SIZE
    warps_per_subp = min(
        GA102_MAX_WARPS_PER_SUBPARTITION,
        GA102_REGS_PER_SUBPARTITION // regs_per_warp,
    )
    max_warps_from_regs = GA102_SUBPARTITIONS * warps_per_subp
    ctas_from_regs = max_warps_from_regs // warps_per_cta

    ctas_from_warps = GA102_MAX_WARPS_PER_SM // warps_per_cta
    ctas_from_blocks = GA102_MAX_CTAS_PER_SM

    if shared_mem_bytes > 0:
        smem_alloc = math.ceil(shared_mem_bytes / GA102_SMEM_GRANULARITY) * GA102_SMEM_GRANULARITY + GA102_SMEM_RESERVED_PER_CTA
        ctas_from_smem = GA102_MAX_SMEM_PER_SM // smem_alloc
    else:
        ctas_from_smem = GA102_MAX_CTAS_PER_SM

    active_ctas = min(ctas_from_regs, ctas_from_warps, ctas_from_blocks, ctas_from_smem)
    active_warps = active_ctas * warps_per_cta
    occupancy = active_warps / GA102_MAX_WARPS_PER_SM

    non_reg_limit = min(ctas_from_warps, ctas_from_blocks, ctas_from_smem)
    reg_bound = (ctas_from_regs <= non_reg_limit) and (active_warps < GA102_MAX_WARPS_PER_SM)

    if active_ctas == ctas_from_regs and ctas_from_regs < non_reg_limit:
        limiter = "regs"
    elif active_ctas == ctas_from_smem and ctas_from_smem < min(ctas_from_warps, ctas_from_blocks):
        limiter = "smem"
    elif active_ctas == ctas_from_blocks and ctas_from_blocks < ctas_from_warps:
        limiter = "blocks"
    elif active_ctas == ctas_from_regs and active_warps < GA102_MAX_WARPS_PER_SM:
        limiter = "regs"
    else:
        limiter = "warps"

    return OccupancyResult(
        active_warps=active_warps,
        active_ctas=active_ctas,
        occupancy=occupancy,
        limiter=limiter,
        reg_bound=reg_bound,
    )


def estimate_saving_ms(
    cost_ms: float,
    occ_before: Optional[OccupancyResult],
    occ_after: Optional[OccupancyResult],
) -> float:
    """Estimate ms saved (positive = faster, negative = slower) via time ~ 1/occupancy where occupancy-bound."""
    if cost_ms <= 0.0 or occ_before is None or occ_after is None:
        return 0.0
    if occ_before.occupancy <= 0.0 or occ_after.occupancy <= 0.0:
        return 0.0
    if abs(occ_before.occupancy - occ_after.occupancy) < 1e-9:
        return 0.0
    if not (occ_before.reg_bound or occ_after.reg_bound):
        return 0.0
    # time_after = cost_ms * (occ_before / occ_after); saving = cost_ms - time_after
    return cost_ms * (1.0 - occ_before.occupancy / occ_after.occupancy)


def match_records(
    before_recs: List[BenchRecord],
    after_recs: List[BenchRecord],
) -> Tuple[List[Tuple[Tuple[str, Optional[int]], BenchRecord, BenchRecord]], List[BenchRecord], List[BenchRecord]]:
    """Match records by hash, adding record number when a hash has multiple records."""
    b_by_hash: Dict[str, List[BenchRecord]] = defaultdict(list)
    a_by_hash: Dict[str, List[BenchRecord]] = defaultdict(list)
    for r in before_recs:
        b_by_hash[r.shader_hash].append(r)
    for r in after_recs:
        a_by_hash[r.shader_hash].append(r)

    matched: List[Tuple[Tuple[str, Optional[int]], BenchRecord, BenchRecord]] = []
    only_before: List[BenchRecord] = []
    only_after: List[BenchRecord] = []

    all_hashes = sorted(set(b_by_hash.keys()) | set(a_by_hash.keys()))
    for h in all_hashes:
        bl = b_by_hash.get(h, [])
        al = a_by_hash.get(h, [])
        if len(bl) == 1 and len(al) == 1:
            matched.append(((h, None), bl[0], al[0]))
        else:
            b_map = {r.rec: r for r in bl}
            a_map = {r.rec: r for r in al}
            for rec_id in sorted(set(b_map.keys()) | set(a_map.keys())):
                br = b_map.get(rec_id)
                ar = a_map.get(rec_id)
                if br is not None and ar is not None:
                    matched.append(((h, rec_id), br, ar))
                elif br is not None:
                    only_before.append(br)
                elif ar is not None:
                    only_after.append(ar)

    return matched, only_before, only_after


def diff_benches(
    before_path: Path,
    after_path: Path,
    zones_path: Optional[Path] = None,
    nsight_path: Optional[Path] = None,
) -> Dict[str, object]:
    before_recs, before_warns = parse_bench(before_path)
    after_recs, after_warns = parse_bench(after_path)
    zones = parse_zones(zones_path) if zones_path else {}
    nsight = parse_nsight_regimes(nsight_path) if nsight_path else {}

    matched, only_before, only_after = match_records(before_recs, after_recs)

    diffs: List[ShaderDiff] = []
    for key, br, ar in matched:
        h = br.shader_hash
        zc = zones.get(h)
        nc = nsight.get(h[:8])
        occ_b = compute_ga102_occupancy(br.regs, br.threads_per_group, br.lds_bytes)
        occ_a = compute_ga102_occupancy(ar.regs, ar.threads_per_group, ar.lds_bytes)
        est_z = estimate_saving_ms(zc.ms_per_frame, occ_b, occ_a) if zc else 0.0
        est_n = estimate_saving_ms(nc.ms_total, occ_b, occ_a) if nc else 0.0
        diffs.append(
            ShaderDiff(
                key=key,
                before=br,
                after=ar,
                zone_cost=zc,
                nsight_cost=nc,
                occ_before=occ_b,
                occ_after=occ_a,
                est_saving_zone_ms=est_z,
                est_saving_nsight_ms=est_n,
            )
        )

    return {
        "diffs": diffs,
        "only_before": only_before,
        "only_after": only_after,
        "warnings": before_warns + after_warns,
        "before_count": len(before_recs),
        "after_count": len(after_recs),
        "has_zones": zones_path is not None,
        "has_nsight": nsight_path is not None,
    }


def _fmt_delta(val: Optional[int]) -> str:
    if val is None:
        return "n/a"
    return f"{val:+d}" if val != 0 else "0"


def _fmt_occ(occ: Optional[OccupancyResult]) -> str:
    if occ is None:
        return "n/a"
    return f"{occ.occupancy * 100:4.0f}%({occ.active_warps}w)"


def _shader_label(d: ShaderDiff) -> str:
    h, rec_id = d.key
    return f"{h}#{rec_id}" if rec_id is not None else h


def format_report(res: Dict[str, object], top: int = 30) -> str:
    diffs: List[ShaderDiff] = res["diffs"]  # type: ignore[assignment]
    only_before: List[BenchRecord] = res["only_before"]  # type: ignore[assignment]
    only_after: List[BenchRecord] = res["only_after"]  # type: ignore[assignment]
    warnings: List[str] = res["warnings"]  # type: ignore[assignment]
    has_zones: bool = bool(res["has_zones"])
    has_nsight: bool = bool(res["has_nsight"])

    lines: List[str] = []

    # Aggregate raw stats & costed stats
    changed = [d for d in diffs if d.has_any_change]
    spv_changed = [d for d in diffs if d.spv_changed]
    worse = [d for d in diffs if d.got_worse]

    # Deduplicate zone/nsight cost by hash when a hash has multiple records
    reg_changed_diffs = [d for d in diffs if d.d_regs is not None and d.d_regs != 0]
    net_regs_freed = -sum(d.d_regs for d in reg_changed_diffs if d.d_regs is not None)

    costed_reg_hashes: Dict[str, float] = {}
    est_zone_by_hash: Dict[str, float] = {}
    for d in reg_changed_diffs:
        if d.zone_cost is not None:
            costed_reg_hashes[d.before.shader_hash] = d.zone_cost.ms_per_frame
            # If multiple records share a hash, average their estimated saving
            prev = est_zone_by_hash.get(d.before.shader_hash)
            est_zone_by_hash[d.before.shader_hash] = (
                d.est_saving_zone_ms if prev is None else (prev + d.est_saving_zone_ms) / 2.0
            )

    costed_zone_ms = sum(costed_reg_hashes.values())
    total_est_zone_ms = sum(est_zone_by_hash.values())

    costed_nsight_hashes: Dict[str, float] = {}
    est_nsight_by_hash: Dict[str, float] = {}
    for d in reg_changed_diffs:
        if d.nsight_cost is not None:
            costed_nsight_hashes[d.before.shader_hash] = d.nsight_cost.ms_total
            prev = est_nsight_by_hash.get(d.before.shader_hash)
            est_nsight_by_hash[d.before.shader_hash] = (
                d.est_saving_nsight_ms if prev is None else (prev + d.est_saving_nsight_ms) / 2.0
            )
    costed_nsight_ms = sum(costed_nsight_hashes.values())
    total_est_nsight_ms = sum(est_nsight_by_hash.values())

    # Headline
    verb = "frees" if net_regs_freed >= 0 else "adds"
    reg_abs = abs(net_regs_freed)
    sign_est = f"{total_est_zone_ms:+.3f}" if total_est_zone_ms != 0 else "0.000"
    lines.append(
        f"HEADLINE: this change {verb} {reg_abs} registers across {len(reg_changed_diffs)} shader record(s) "
        f"on costed shaders worth {costed_zone_ms:.3f} ms/frame; est. {sign_est} ms/frame "
        f"(GA102 occupancy estimate; positive = faster)."
    )
    if has_nsight:
        sign_n = f"{total_est_nsight_ms:+.3f}" if total_est_nsight_ms != 0 else "0.000"
        lines.append(
            f"  Nsight (capture-total <=8ms): {len(costed_nsight_hashes)} affected shader(s) worth "
            f"{costed_nsight_ms:.3f} ms total; est. {sign_n} ms total."
        )
    lines.append(
        "  NOTE: est. ms is an occupancy-only estimate (time ~ 1/occupancy where register-occupancy-bound on "
        "RTX 3090 / GA102: 65,536 regs/SM, 48 warps/SM, 256 regs/warp granularity). "
        "Shaders bound by ALU, memory bandwidth, or barriers will see smaller gains."
    )

    # Raw deltas without model
    raw_d_regs = sum(d.d_regs for d in diffs if d.d_regs is not None)
    raw_d_bin = sum(d.d_bin for d in diffs if d.d_bin is not None)
    raw_d_lds = sum(d.d_lds for d in diffs)
    raw_d_insts = sum(d.d_insts for d in diffs)
    raw_d_blocks = sum(d.d_blocks for d in diffs)
    raw_d_spill = sum(d.d_spill for d in diffs if d.d_spill is not None)
    missing_drv = sum(1 for d in diffs if d.before.driver is None or d.after.driver is None)

    lines.append("")
    lines.append("== Raw Deltas (no occupancy model) ==")
    lines.append(
        f"  Matched: {len(diffs)} records (before={res['before_count']}, after={res['after_count']}, "
        f"only_before={len(only_before)}, only_after={len(only_after)}, missing_driver_stats={missing_drv})"
    )
    lines.append(
        f"  Changed records: {len(changed)} | SPIR-V hash changed: {len(spv_changed)} | Got worse: {len(worse)}"
    )
    lines.append(
        f"  Sum deltas: regs={raw_d_regs:+d}, bin={raw_d_bin:+d} B, lds={raw_d_lds:+d} B, "
        f"insts={raw_d_insts:+d}, blocks={raw_d_blocks:+d}, spill/lmem={raw_d_spill:+d} B"
    )
    if warnings:
        lines.append(f"  Parser warnings ({len(warnings)}): " + "; ".join(warnings[:5]))

    # Table sorted by weighted impact
    lines.append("")
    lines.append(f"== Top {top} Shaders by Weighted Impact ==")
    if not changed:
        lines.append("  (no shader changes detected)")
    else:
        def impact_key(d: ShaderDiff) -> Tuple[float, float, float, int]:
            z_imp = abs(d.est_saving_zone_ms)
            n_imp = abs(d.est_saving_nsight_ms)
            z_cost = d.zone_cost.ms_per_frame if d.zone_cost else 0.0
            n_cost = d.nsight_cost.ms_total if d.nsight_cost else 0.0
            reg_mag = abs(d.d_regs or 0)
            return (z_imp, z_cost * max(1, reg_mag), n_imp + n_cost * 0.01, reg_mag)

        ranked = sorted(changed, key=impact_key, reverse=True)[:top]
        hdr = (
            f"{'shader':<21} {'zone_ms':>7} "
            + (f"{'ns_ms':>6} " if has_nsight else "")
            + f"{'regs':>9} {'occ_b->a':>19} {'est_ms':>8} {'d_bin':>7} {'d_lds':>6} {'d_inst':>7} {'d_blk':>6} {'d_spl':>6} {'spv':>3}"
        )
        lines.append(hdr)
        lines.append("-" * len(hdr))
        for d in ranked:
            z_s = f"{d.zone_cost.ms_per_frame:7.3f}" if d.zone_cost else f"{'-':>7}"
            n_s = (f"{d.nsight_cost.ms_total:6.2f} " if d.nsight_cost else f"{'-':>6} ") if has_nsight else ""
            rb = str(d.before.regs) if d.before.regs is not None else "?"
            ra = str(d.after.regs) if d.after.regs is not None else "?"
            regs_s = f"{rb}->{ra}"
            occ_s = f"{_fmt_occ(d.occ_before)}->{_fmt_occ(d.occ_after)}"
            est_s = f"{d.est_saving_zone_ms:+8.4f}" if d.zone_cost else (
                f"{d.est_saving_nsight_ms:+7.3f}*" if (has_nsight and d.nsight_cost) else f"{'-':>8}"
            )
            lines.append(
                f"{_shader_label(d):<21} {z_s} {n_s}{regs_s:>9} {occ_s:>19} {est_s:>8} "
                f"{_fmt_delta(d.d_bin):>7} {_fmt_delta(d.d_lds):>6} {_fmt_delta(d.d_insts):>7} "
                f"{_fmt_delta(d.d_blocks):>6} {_fmt_delta(d.d_spill):>6} {'CHG' if d.spv_changed else '.':>3}"
            )
        if has_nsight:
            lines.append("  (* est_ms marked with '*' uses Nsight capture-total ms when zone ms/frame is absent)")

    # Every shader whose translation (SPIR-V hash) changed
    lines.append("")
    lines.append(f"== All Shaders Whose Translation Changed ({len(spv_changed)}) ==")
    if not spv_changed:
        lines.append("  (none)")
    else:
        for d in sorted(spv_changed, key=lambda x: (x.before.shader_hash, x.before.rec)):
            z_s = f"zone={d.zone_cost.ms_per_frame:.3f}ms/f" if d.zone_cost else "zone=-"
            lines.append(
                f"  {_shader_label(d):<21} spv {d.before.spirv_xxh3[:10]}->{d.after.spirv_xxh3[:10]}  "
                f"regs={d.before.regs}->{d.after.regs} ({_fmt_delta(d.d_regs)})  "
                f"insts={_fmt_delta(d.d_insts)}  blocks={_fmt_delta(d.d_blocks)}  "
                f"bin={_fmt_delta(d.d_bin)}  lds={_fmt_delta(d.d_lds)}  spill={_fmt_delta(d.d_spill)}  {z_s}"
            )

    # Shaders that got worse
    lines.append("")
    lines.append(f"== Shaders That Got Worse ({len(worse)}) ==")
    if not worse:
        lines.append("  (none)")
    else:
        for d in sorted(
            worse,
            key=lambda x: (
                -(x.d_regs or 0),
                -(x.d_spill or 0),
                -(x.zone_cost.ms_per_frame if x.zone_cost else 0.0),
            ),
        ):
            z_s = f"zone={d.zone_cost.ms_per_frame:.3f}ms/f" if d.zone_cost else "zone=-"
            lines.append(
                f"  {_shader_label(d):<21} regs={d.before.regs}->{d.after.regs} ({_fmt_delta(d.d_regs)})  "
                f"occ={_fmt_occ(d.occ_before)}->{_fmt_occ(d.occ_after)}  "
                f"spill={_fmt_delta(d.d_spill)}  bin={_fmt_delta(d.d_bin)}  insts={_fmt_delta(d.d_insts)}  {z_s}"
            )

    return "\n".join(lines) + "\n"


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Diff two shader bench outputs weighted by real GPU cost.")
    ap.add_argument("bench_before", type=Path, help="Baseline bench output text file")
    ap.add_argument("bench_after", type=Path, help="Modified bench output text file")
    ap.add_argument("--cost", type=Path, default=None, help="In-game GPU zones file (zones_*.txt)")
    ap.add_argument("--cost-nsight", type=Path, default=None, help="Nsight regimes summary file (regimes_*.txt)")
    ap.add_argument("--top", type=int, default=30, help="Number of top shaders to display (default: 30)")
    args = ap.parse_args(argv)

    res = diff_benches(args.bench_before, args.bench_after, args.cost, args.cost_nsight)
    sys.stdout.write(format_report(res, top=args.top))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())