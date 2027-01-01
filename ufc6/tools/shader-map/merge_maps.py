#!/usr/bin/env python3
# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

"""Merge multiple tester shader_map.json files into a single deduplicated shader_map.json.

Usage:
    python -I merge_maps.py <out_shader_map.json> <map1.json> <map2.json> [...]

Takes the union of records keyed by (shader_hash, stage, push_data_start_dword,
user_data_base, user_data_count, wave_size, code_digest, back_code_digest, meta_b64),
keeps the preferred location per blob (eboot.bin > .prx > fewest segments > path > offset),
and rejects any input that contains raw code bytes or an incompatible format version.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
from typing import Dict, Optional, Sequence, Tuple

MAP_FORMAT_VERSION = 1
JOURNAL_VERSION = 10
FORBIDDEN_KEYS = {"code", "back_code", "code_b64", "code_hex", "bytes"}


def file_priority(rel_path: str) -> Tuple[int, str]:
    norm = rel_path.replace("\\", "/")
    base = os.path.basename(norm).lower()
    if base == "eboot.bin":
        return (0, norm)
    if base.endswith(".prx") or base.endswith(".sprx"):
        return (1, norm)
    return (2, norm)


def is_better_location(cand: dict, cur: Optional[dict]) -> bool:
    if cur is None:
        return True
    c_key = (file_priority(cand["file"])[0], len(cand["segments"]), cand["file"], cand["offset"])
    k_key = (file_priority(cur["file"])[0], len(cur["segments"]), cur["file"], cur["offset"])
    return c_key < k_key


def validate_no_code_bytes(obj: object, path: str) -> None:
    if isinstance(obj, dict):
        bad = FORBIDDEN_KEYS.intersection(obj.keys())
        if bad:
            raise ValueError(f"{path}: forbidden raw-code field(s) present: {sorted(bad)}")
        for v in obj.values():
            validate_no_code_bytes(v, path)
    elif isinstance(obj, list):
        for item in obj:
            validate_no_code_bytes(item, path)


def record_key(rec: dict) -> tuple:
    return (
        rec["shader_hash"],
        int(rec["stage"]),
        int(rec["push_data_start_dword"]),
        int(rec["user_data_base"]),
        int(rec["user_data_count"]),
        int(rec["wave_size"]),
        rec["code_digest"],
        rec.get("back_code_digest", ""),
        rec["meta_b64"],
    )


def merge_maps(out_path: str, input_paths: Sequence[str]) -> dict:
    merged_blobs: Dict[str, dict] = {}
    merged_records: Dict[tuple, dict] = {}
    shader_hash_to_digest: Dict[str, str] = {}
    conflicts = 0

    for path in input_paths:
        with open(path, "r", encoding="utf-8") as f:
            data = json.load(f)
        if data.get("format_version") != MAP_FORMAT_VERSION:
            raise ValueError(
                f"{path}: unsupported format_version={data.get('format_version')} "
                f"(expected {MAP_FORMAT_VERSION})"
            )
        if data.get("journal_version") != JOURNAL_VERSION:
            raise ValueError(
                f"{path}: unsupported journal_version={data.get('journal_version')} "
                f"(expected {JOURNAL_VERSION})"
            )
        validate_no_code_bytes(data, path)

        for digest, loc in data.get("blobs", {}).items():
            norm_loc = {
                "size": int(loc["size"]),
                "file": str(loc["file"]).replace("\\", "/"),
                "offset": int(loc["offset"]),
                "segments": [[int(s[0]), int(s[1])] for s in loc["segments"]],
            }
            if is_better_location(norm_loc, merged_blobs.get(digest)):
                merged_blobs[digest] = norm_loc

        for rec in data.get("records", []):
            code_dig = rec["code_digest"]
            back_dig = rec.get("back_code_digest", "")
            if code_dig not in merged_blobs or (back_dig and back_dig not in merged_blobs):
                print(
                    f"warning: {path}: skipping record {rec.get('shader_hash')} with missing blob",
                    file=sys.stderr,
                )
                continue
            prev_dig = shader_hash_to_digest.get(rec["shader_hash"])
            if prev_dig is not None and prev_dig != code_dig:
                conflicts += 1
                print(
                    f"warning: {path}: shader_hash {rec['shader_hash']} has different code_digest "
                    f"(another game version); keeping both under distinct code_digest",
                    file=sys.stderr,
                )
            else:
                shader_hash_to_digest[rec["shader_hash"]] = code_dig

            key = record_key(rec)
            if key not in merged_records:
                merged_records[key] = {
                    "shader_hash": rec["shader_hash"],
                    "stage": int(rec["stage"]),
                    "push_data_start_dword": int(rec["push_data_start_dword"]),
                    "user_data_base": int(rec["user_data_base"]),
                    "user_data_count": int(rec["user_data_count"]),
                    "wave_size": int(rec["wave_size"]),
                    "code_digest": code_dig,
                    "code_size": int(rec["code_size"]),
                    "back_code_digest": back_dig,
                    "back_code_size": int(rec.get("back_code_size", 0)),
                    "meta_b64": rec["meta_b64"],
                }

    used_blobs = set()
    for rec in merged_records.values():
        used_blobs.add(rec["code_digest"])
        if rec["back_code_digest"]:
            used_blobs.add(rec["back_code_digest"])

    result = {
        "format_version": MAP_FORMAT_VERSION,
        "journal_version": JOURNAL_VERSION,
        "blobs": {d: merged_blobs[d] for d in sorted(used_blobs)},
        "records": [merged_records[k] for k in sorted(merged_records.keys())],
    }

    out_dir = os.path.dirname(os.path.abspath(out_path))
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)
    tmp_path = out_path + ".tmp"
    with open(tmp_path, "w", encoding="utf-8") as f:
        json.dump(result, f, separators=(",", ":"))
    os.replace(tmp_path, out_path)

    print(
        f"merged {len(input_paths)} maps -> {len(result['blobs'])} blobs, "
        f"{len(result['records'])} records (hash_conflicts={conflicts})",
        flush=True,
    )
    return result


def main(argv: Sequence[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Merge multiple shader_map.json files.")
    ap.add_argument("output", help="Output merged shader_map.json path")
    ap.add_argument("inputs", nargs="+", help="Input shader_map.json files")
    args = ap.parse_args(argv)
    merge_maps(args.output, args.inputs)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
