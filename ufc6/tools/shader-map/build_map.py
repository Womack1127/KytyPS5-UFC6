#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

"""Build a vendor-neutral, code-free shader_map.json from a Kyty v10 journal and game folder.

Usage:
    python -I build_map.py <journal.shaders> <game_root> <out_shader_map.json> [--workers N] [--exhaustive]

The output contains ONLY relative file paths, byte offsets/segments, 128-bit content digests,
and Kyty's own non-code permutation metadata. It never stores guest shader code bytes.
"""

from __future__ import annotations

import argparse
import base64
from concurrent.futures import ProcessPoolExecutor
import json
import os
import struct
import sys
import time
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np

JOURNAL_MAGIC = b"KYTYSHDR"
JOURNAL_VERSION = 10
MAP_FORMAT_VERSION = 1
STAGE_COMPUTE = 4

# Frostbite stored-block header:
# [flags u8 = 0][dsize u24 BE][codec u8][0x7N u8][csize u16 BE]
# with csize = (N << 16) | u16 and 0 < dsize <= 0x40000.
CHUNK_SIZE = 16 << 20
OVERLAP_SIZE = 512 << 10


def blob_digest128(data: bytes) -> str:
    """Deterministic 128-bit digest matching C++ Digest128Hex (zero external dependencies)."""
    mask = 0xFFFFFFFFFFFFFFFF
    h1 = 0xCBF29CE484222325
    h2 = (0x9E3779B97F4A7C15 ^ len(data)) & mask
    for b in data:
        h1 = ((h1 ^ b) * 0x100000001B3) & mask
        h2 = (((h2 ^ ((b + 0x51) & 0xFF)) * 0x9E3779B185EBCA87) ^ (h2 >> 29)) & mask
    return f"{h1:016x}{h2:016x}"


def parse_frostbite_header(buf: memoryview | bytes, pos: int) -> Optional[Tuple[int, int, int]]:
    """Return (codec, dsize, csize) if buf[pos:pos+8] is a valid Frostbite block header."""
    if pos < 0 or pos + 8 > len(buf):
        return None
    if buf[pos] != 0 or (buf[pos + 5] & 0xF0) != 0x70:
        return None
    dsize = (buf[pos + 1] << 16) | (buf[pos + 2] << 8) | buf[pos + 3]
    csize = ((buf[pos + 5] & 0x0F) << 16) | (buf[pos + 6] << 8) | buf[pos + 7]
    codec = buf[pos + 4]
    if dsize == 0 or dsize > 0x40000 or csize == 0 or csize > 0x40000:
        return None
    if codec == 0 and csize != dsize:
        return None
    return codec, dsize, csize


def canonicalize_meta(stage: int, meta: bytes) -> bytes:
    """Strip GPU-vendor-dependent fields from v10 metadata so maps are vendor-neutral.

    For Compute (stage == 4), ShaderComputeInputInfo sits at the end of meta:
      - host_subgroup_size is at -11 * 4 bytes from end (32 on NVIDIA, 64 on AMD wave64)
      - lds_storage is at -1 * 4 bytes from end (depends on maxComputeSharedMemorySize)
    Canonicalize them to (64, 0); the emulator adapts them to the live host GPU on load.
    """
    if stage == STAGE_COMPUTE and len(meta) >= 16 * 4:
        buf = bytearray(meta)
        host_sg = struct.unpack_from("<I", buf, len(buf) - 11 * 4)[0]
        lds_st = struct.unpack_from("<I", buf, len(buf) - 4)[0]
        if host_sg in (32, 64) and lds_st in (0, 1):
            struct.pack_into("<I", buf, len(buf) - 11 * 4, 64)
            struct.pack_into("<I", buf, len(buf) - 4, 0)
            return bytes(buf)
    return meta


def parse_journal(journal_path: str) -> Tuple[int, Dict[str, bytes], List[dict]]:
    """Parse a Kyty v10 .shaders journal into (version, blobs_by_digest, records)."""
    with open(journal_path, "rb") as f:
        blob = f.read()
    if len(blob) < 16 or blob[:8] != JOURNAL_MAGIC:
        raise ValueError(f"Not a Kyty shader journal: {journal_path}")
    ver, keylen = struct.unpack_from("<II", blob, 8)
    if ver != JOURNAL_VERSION:
        raise ValueError(f"Unsupported journal version {ver} (expected {JOURNAL_VERSION})")
    off = 16 + keylen
    if off > len(blob):
        raise ValueError("Truncated journal header")

    blobs: Dict[str, bytes] = {}
    records: List[dict] = []
    seen_records = set()

    while off + 12 <= len(blob):
        rec_len, _checksum = struct.unpack_from("<IQ", blob, off)
        off += 12
        if rec_len == 0 or off + rec_len > len(blob):
            break
        body = blob[off : off + rec_len]
        off += rec_len
        if len(body) < 36:
            continue

        stage, shader_hash, push_start, ud_base, ud_count, wave_size = struct.unpack_from(
            "<IQIIII", body, 0
        )
        pos = 28
        code_words = struct.unpack_from("<I", body, pos)[0]
        pos += 4
        code_bytes_len = code_words * 4
        if pos + code_bytes_len + 4 > len(body):
            continue
        code = body[pos : pos + code_bytes_len]
        pos += code_bytes_len

        back_words = struct.unpack_from("<I", body, pos)[0]
        pos += 4
        back_bytes_len = back_words * 4
        if pos + back_bytes_len > len(body):
            continue
        back_code = body[pos : pos + back_bytes_len]
        pos += back_bytes_len

        meta = canonicalize_meta(stage, body[pos:])

        code_hash = blob_digest128(code)
        blobs.setdefault(code_hash, code)

        back_hash = ""
        if back_bytes_len > 0:
            back_hash = blob_digest128(back_code)
            blobs.setdefault(back_hash, back_code)

        meta_b64 = base64.b64encode(meta).decode("ascii")
        rec_key = (
            f"{shader_hash:016x}",
            stage,
            push_start,
            ud_base,
            ud_count,
            wave_size,
            code_hash,
            back_hash,
            meta_b64,
        )
        if rec_key in seen_records:
            continue
        seen_records.add(rec_key)
        records.append(
            {
                "shader_hash": f"{shader_hash:016x}",
                "stage": stage,
                "push_data_start_dword": push_start,
                "user_data_base": ud_base,
                "user_data_count": ud_count,
                "wave_size": wave_size,
                "code_digest": code_hash,
                "code_size": code_bytes_len,
                "back_code_digest": back_hash,
                "back_code_size": back_bytes_len,
                "meta_b64": meta_b64,
            }
        )

    return ver, blobs, records


def file_priority(rel_path: str) -> Tuple[int, str]:
    """Lower is better: eboot.bin first, then .prx/.sprx, then .cas/other."""
    norm = rel_path.replace("\\", "/")
    base = os.path.basename(norm).lower()
    if base == "eboot.bin":
        return (0, norm)
    if base.endswith(".prx") or base.endswith(".sprx"):
        return (1, norm)
    return (2, norm)


def is_better_location(cand: dict, cur: Optional[dict]) -> bool:
    """Prefer eboot.bin/.prx, then fewest segments, then deterministic path/offset."""
    if cur is None:
        return True
    c_key = (file_priority(cand["file"])[0], len(cand["segments"]), cand["file"], cand["offset"])
    k_key = (file_priority(cur["file"])[0], len(cur["segments"]), cur["file"], cur["offset"])
    return c_key < k_key


def match_with_block_headers(
    data: bytes, needle_pos: int, code: bytes, needle_off: int, chunk_file_offset: int
) -> Optional[List[List[int]]]:
    """Match `code` around `needle_pos` (where `code[needle_off:needle_off+8]` sits).

    Fast path: single contiguous match.
    Slow path: walks backward and forward skipping valid 8-byte Frostbite codec-0 block headers.
    """
    code_len = len(code)
    cstart = needle_pos - needle_off
    if cstart >= 0 and cstart + code_len <= len(data):
        if data[cstart : cstart + code_len] == code:
            return [[chunk_file_offset + cstart, code_len]]

    back_segs: List[Tuple[int, int]] = []
    fpos = needle_pos
    cpos = needle_off
    seg_end = needle_pos
    while cpos > 0:
        if fpos <= 0:
            return None
        if data[fpos - 1] == code[cpos - 1]:
            fpos -= 1
            cpos -= 1
            continue
        hdr = parse_frostbite_header(data, fpos - 8)
        if hdr is None or hdr[0] != 0:
            return None
        if seg_end > fpos:
            back_segs.append((fpos, seg_end - fpos))
        fpos -= 8
        seg_end = fpos
    if seg_end > fpos:
        back_segs.append((fpos, seg_end - fpos))
    back_segs.reverse()

    fwd_segs: List[Tuple[int, int]] = []
    fpos = needle_pos
    cpos = needle_off
    seg_start = needle_pos
    data_len = len(data)
    while cpos < code_len:
        if fpos >= data_len:
            return None
        if data[fpos] == code[cpos]:
            fpos += 1
            cpos += 1
            continue
        hdr = parse_frostbite_header(data, fpos)
        if hdr is None or hdr[0] != 0:
            return None
        if fpos > seg_start:
            fwd_segs.append((seg_start, fpos - seg_start))
        fpos += 8
        seg_start = fpos
    if fpos > seg_start:
        fwd_segs.append((seg_start, fpos - seg_start))

    segs = back_segs
    for s_off, s_len in fwd_segs:
        if segs and segs[-1][0] + segs[-1][1] == s_off:
            segs[-1] = (segs[-1][0], segs[-1][1] + s_len)
        else:
            segs.append((s_off, s_len))

    if sum(s[1] for s in segs) != code_len:
        return None
    rebuilt = b"".join(data[s_off : s_off + s_len] for s_off, s_len in segs)
    if rebuilt != code:
        return None
    return [[chunk_file_offset + s_off, s_len] for s_off, s_len in segs]


_W_BLOBS: Dict[str, bytes] = {}
_W_NEEDLE_OFF: Dict[str, int] = {}
_W_NEEDLES: Dict[int, List[str]] = {}
_W_KEYS64: Optional[np.ndarray] = None
_W_KEYS32: Optional[np.ndarray] = None
_W_LUT20: Optional[np.ndarray] = None
_W_GAME_ROOT: str = ""


def _init_worker(blobs: Dict[str, bytes], game_root: str) -> None:
    global _W_BLOBS, _W_NEEDLE_OFF, _W_NEEDLES, _W_KEYS64, _W_KEYS32, _W_LUT20, _W_GAME_ROOT
    _W_BLOBS = blobs
    _W_GAME_ROOT = game_root
    _W_NEEDLE_OFF = {}
    _W_NEEDLES = {}
    for digest, code in blobs.items():
        if len(code) < 8:
            continue
        noff = 64 if len(code) >= 96 else 0
        _W_NEEDLE_OFF[digest] = noff
        k64 = struct.unpack_from("<Q", code, noff)[0]
        _W_NEEDLES.setdefault(k64, []).append(digest)
    if _W_NEEDLES:
        _W_KEYS64 = np.array(sorted(_W_NEEDLES.keys()), dtype=np.uint64)
        _W_KEYS32 = np.unique((_W_KEYS64 & np.uint64(0xFFFFFFFF)).astype(np.uint32))
        _W_LUT20 = np.zeros(1 << 20, dtype=np.uint8)
        _W_LUT20[(_W_KEYS32 & np.uint32(0xFFFFF)).astype(np.int64)] = 1
    else:
        _W_KEYS64 = np.empty(0, dtype=np.uint64)
        _W_KEYS32 = np.empty(0, dtype=np.uint32)
        _W_LUT20 = np.zeros(1 << 20, dtype=np.uint8)


def _scan_file(path: str) -> Tuple[str, int, Dict[str, dict]]:
    rel_path = os.path.relpath(path, _W_GAME_ROOT).replace("\\", "/")
    found: Dict[str, dict] = {}
    if _W_KEYS64 is None or len(_W_KEYS64) == 0:
        return rel_path, 0, found

    keys64 = _W_KEYS64
    keys32 = _W_KEYS32
    lut20 = _W_LUT20
    needles = _W_NEEDLES
    blobs = _W_BLOBS
    needle_off = _W_NEEDLE_OFF

    total_read = 0
    try:
        with open(path, "rb") as f:
            base = 0
            tail = b""
            while True:
                chunk = f.read(CHUNK_SIZE)
                if not chunk:
                    break
                total_read += len(chunk)
                data = tail + chunk if tail else chunk
                chunk_start = base - len(tail)
                data_len = len(data)
                if data_len < 8:
                    tail = data
                    base += len(chunk)
                    continue

                arr = np.frombuffer(data, dtype=np.uint8)
                for k in range(4):
                    usable = (data_len - k) // 4
                    if usable <= 0:
                        continue
                    v32 = np.frombuffer(data, dtype=np.uint32, count=usable, offset=k)
                    cand_idx = np.nonzero(lut20[v32 & np.uint32(0xFFFFF)])[0]
                    if len(cand_idx) == 0:
                        continue
                    vals32 = v32[cand_idx]
                    s32 = np.searchsorted(keys32, vals32)
                    s32[s32 == len(keys32)] = 0
                    m32 = cand_idx[keys32[s32] == vals32]
                    if len(m32) == 0:
                        continue

                    cand = k + m32 * 4
                    cand = cand[cand + 8 <= data_len]
                    if len(cand) == 0:
                        continue
                    view = np.zeros(len(cand), dtype=np.uint64)
                    for b in range(8):
                        view |= arr[cand + b].astype(np.uint64) << np.uint64(8 * b)
                    s64 = np.searchsorted(keys64, view)
                    s64[s64 == len(keys64)] = 0
                    for i in np.nonzero(keys64[s64] == view)[0]:
                        pos = int(cand[i])
                        k64 = int(view[i])
                        for digest in needles[k64]:
                            existing = found.get(digest)
                            if existing is not None and len(existing["segments"]) == 1:
                                continue
                            segs = match_with_block_headers(
                                data, pos, blobs[digest], needle_off[digest], chunk_start
                            )
                            if segs is None:
                                continue
                            loc = {
                                "size": len(blobs[digest]),
                                "file": rel_path,
                                "offset": segs[0][0],
                                "segments": segs,
                            }
                            if is_better_location(loc, existing):
                                found[digest] = loc

                tail = data[-OVERLAP_SIZE:] if data_len > OVERLAP_SIZE else data
                base += len(chunk)
    except OSError as exc:
        print(f"warning: failed to read {rel_path}: {exc}", file=sys.stderr, flush=True)
    return rel_path, total_read, found


def collect_game_files(game_root: str) -> Tuple[List[str], List[str]]:
    prio: List[str] = []
    other: List[str] = []
    for root, dirs, files in os.walk(game_root):
        dirs.sort()
        for name in sorted(files):
            full = os.path.join(root, name)
            rel = os.path.relpath(full, game_root).replace("\\", "/")
            if file_priority(rel)[0] < 2:
                prio.append(full)
            else:
                other.append(full)
    prio.sort(key=lambda p: file_priority(os.path.relpath(p, game_root)))
    other.sort(key=lambda p: os.path.relpath(p, game_root).replace("\\", "/"))
    return prio, other


def build_map(
    journal_path: str,
    game_root: str,
    out_path: str,
    workers: int,
    exhaustive: bool,
) -> dict:
    t0 = time.monotonic()
    ver, blobs, records = parse_journal(journal_path)
    print(
        f"journal v{ver}: {len(records)} unique records, {len(blobs)} unique code blobs",
        flush=True,
    )

    prio_files, other_files = collect_game_files(game_root)
    best_locs: Dict[str, dict] = {}
    bytes_scanned = 0

    if prio_files:
        _init_worker(blobs, game_root)
        for path in prio_files:
            rel, sz, fhits = _scan_file(path)
            bytes_scanned += sz
            for digest, loc in fhits.items():
                if is_better_location(loc, best_locs.get(digest)):
                    best_locs[digest] = loc
        print(
            f"phase 1 (eboot/prx): {len(best_locs)}/{len(blobs)} blobs located "
            f"({bytes_scanned / (1 << 20):.1f} MiB in {time.monotonic() - t0:.1f}s)",
            flush=True,
        )

    remaining = {
        digest: code
        for digest, code in blobs.items()
        if exhaustive
        or digest not in best_locs
        or file_priority(best_locs[digest]["file"])[0] >= 2
        or len(best_locs[digest]["segments"]) > 1
    }

    if remaining and other_files:
        n_workers = max(1, min(workers, len(other_files)))
        if n_workers == 1:
            _init_worker(remaining, game_root)
            for path in other_files:
                rel, sz, fhits = _scan_file(path)
                bytes_scanned += sz
                for digest, loc in fhits.items():
                    if is_better_location(loc, best_locs.get(digest)):
                        best_locs[digest] = loc
                if not exhaustive and all(
                    d in best_locs and len(best_locs[d]["segments"]) == 1 for d in remaining
                ):
                    break
        else:
            with ProcessPoolExecutor(
                max_workers=n_workers, initializer=_init_worker, initargs=(remaining, game_root)
            ) as pool:
                for rel, sz, fhits in pool.map(_scan_file, other_files, chunksize=1):
                    bytes_scanned += sz
                    for digest, loc in fhits.items():
                        if is_better_location(loc, best_locs.get(digest)):
                            best_locs[digest] = loc
                    if not exhaustive and all(
                        d in best_locs and len(best_locs[d]["segments"]) == 1 for d in remaining
                    ):
                        pool.shutdown(wait=False, cancel_futures=True)
                        break

    mapped_records = [
        r
        for r in records
        if r["code_digest"] in best_locs
        and (not r["back_code_digest"] or r["back_code_digest"] in best_locs)
    ]
    missing_blobs = sorted(set(blobs.keys()) - set(best_locs.keys()))

    shader_map = {
        "format_version": MAP_FORMAT_VERSION,
        "journal_version": ver,
        "blobs": {d: best_locs[d] for d in sorted(best_locs.keys())},
        "records": mapped_records,
    }

    out_dir = os.path.dirname(os.path.abspath(out_path))
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)
    tmp_path = out_path + ".tmp"
    with open(tmp_path, "w", encoding="utf-8") as f:
        json.dump(shader_map, f, separators=(",", ":"))
    os.replace(tmp_path, out_path)

    elapsed = max(time.monotonic() - t0, 1e-6)
    gib = bytes_scanned / (1 << 30)
    print(
        f"done: {len(best_locs)}/{len(blobs)} blobs, {len(mapped_records)}/{len(records)} records, "
        f"{len(missing_blobs)} missing, {gib:.2f} GiB in {elapsed:.1f}s "
        f"({gib / elapsed * 60:.1f} GiB/min)",
        flush=True,
    )
    return shader_map


def main(argv: Sequence[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build a code-free shader_map.json from a Kyty journal.")
    ap.add_argument("journal", help="Path to <TITLE_ID>.shaders journal")
    ap.add_argument("game_root", help="Path to unpacked game root directory")
    ap.add_argument("output", help="Output shader_map.json path")
    ap.add_argument(
        "--workers",
        type=int,
        default=min(os.cpu_count() or 4, 8),
        help="Parallel scanner worker processes (default: min(cpus, 8))",
    )
    ap.add_argument(
        "--exhaustive",
        action="store_true",
        help="Scan every file even after all shaders have a 1-segment match",
    )
    args = ap.parse_args(argv)
    build_map(args.journal, args.game_root, args.output, args.workers, args.exhaustive)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
