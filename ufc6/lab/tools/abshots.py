#!/usr/bin/env python3
"""Compare before/after screenshots captured by KYTY_DEBUG_AB_SHOTS=<dir>.

Reads pairs of PNGs named:
    flip_<NNNN>_before_win<WWWW>_ab-<on|off>_f<FFFFFF>.png
    flip_<NNNN>_after_win<WWWW>_ab-<on|off>_f<FFFFFF>.png

For each flip, computes:
  - Mean absolute RGB channel difference (0..255)
  - Percentage of pixels whose max RGB channel diff exceeds --threshold (default 16)
  - A false-color heatmap PNG highlighting where the image changed

Flags flips whose difference is far above the run's median (using both a median
ratio and a MAD-based threshold) so normal camera/fighter motion does not cause
false positives.

Dependencies: Python 3.9+ stdlib only. Uses numpy automatically when installed
for fast (~50 ms per 1440p pair) processing; falls back to pure stdlib if not.
"""

from __future__ import annotations

import argparse
import csv
import math
import re
import statistics
import struct
import sys
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import Optional

try:
    import numpy as np  # type: ignore
except ImportError:
    np = None  # type: ignore

SHOT_RE = re.compile(
    r"^flip_(?P<flip>\d+)_(?P<role>before|after)_win(?P<win>\d+)_ab-(?P<ab>on|off)_f(?P<frame>\d+)\.png$"
)
PNG_SIG = b"\x89PNG\r\n\x1a\n"


@dataclass
class ShotMeta:
    path: Path
    flip: int
    role: str
    window: int
    ab: str
    frame: int


@dataclass
class FlipResult:
    flip: int
    before: ShotMeta
    after: ShotMeta
    width: int
    height: int
    mean_abs_diff: float
    pct_over_thresh: float
    max_diff: int
    heatmap_path: Optional[Path]
    flagged: bool = False
    reasons: str = ""


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def read_png_rgb(path: Path) -> tuple[int, int, bytes]:
    """Minimal stdlib PNG decoder supporting 8-bit RGB (type 2) and RGBA (type 6)."""
    data = path.read_bytes()
    if len(data) < 8 or data[:8] != PNG_SIG:
        raise ValueError(f"{path}: not a PNG file")

    pos = 8
    width = height = bit_depth = color_type = 0
    idat_parts: list[bytes] = []

    while pos + 8 <= len(data):
        length, ctype = struct.unpack(">I4s", data[pos : pos + 8])
        pos += 8
        chunk = data[pos : pos + length]
        pos += length + 4  # skip data + CRC
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, comp, filt, interlace = struct.unpack(
                ">IIBBBBB", chunk
            )
            if bit_depth != 8 or color_type not in (2, 6) or comp != 0 or filt != 0 or interlace != 0:
                raise ValueError(
                    f"{path}: unsupported PNG format (bit_depth={bit_depth}, color_type={color_type}, interlace={interlace})"
                )
        elif ctype == b"IDAT":
            idat_parts.append(chunk)
        elif ctype == b"IEND":
            break

    if width == 0 or height == 0 or not idat_parts:
        raise ValueError(f"{path}: missing IHDR or IDAT")

    bpp = 3 if color_type == 2 else 4
    stride = width * bpp
    raw = zlib.decompress(b"".join(idat_parts))
    expected = height * (1 + stride)
    if len(raw) != expected:
        raise ValueError(f"{path}: unexpected decompressed size {len(raw)} != {expected}")

    # Fast path when all scanlines use filter 0 (None), which our engine writer always emits.
    if np is not None:
        arr = np.frombuffer(raw, dtype=np.uint8).reshape(height, 1 + stride)
        if np.all(arr[:, 0] == 0):
            pixels = arr[:, 1:].reshape(height, width, bpp)
            if bpp == 4:
                pixels = np.ascontiguousarray(pixels[:, :, :3])
            return width, height, pixels.tobytes()

    # General unfilter path (handles PNG filter types 0..4).
    out = bytearray(height * width * 3)
    prev = bytes(stride)
    in_pos = 0
    out_pos = 0
    for _ in range(height):
        ftype = raw[in_pos]
        in_pos += 1
        row = bytearray(raw[in_pos : in_pos + stride])
        in_pos += stride
        if ftype == 1:  # Sub
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif ftype == 2:  # Up
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif ftype == 3:  # Average
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:  # Paeth
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth(a, b, c)) & 0xFF
        elif ftype != 0:
            raise ValueError(f"{path}: unknown PNG filter {ftype}")

        if bpp == 3:
            out[out_pos : out_pos + stride] = row
            out_pos += stride
        else:
            for x in range(0, stride, 4):
                out[out_pos] = row[x]
                out[out_pos + 1] = row[x + 1]
                out[out_pos + 2] = row[x + 2]
                out_pos += 3
        prev = bytes(row)

    return width, height, bytes(out)


def _png_chunk(ctype: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(ctype)
    crc = zlib.crc32(payload, crc) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)


def write_png_rgb(path: Path, width: int, height: int, rgb: bytes) -> None:
    """Write a compressed 24-bit RGB PNG using only Python stdlib."""
    stride = width * 3
    if np is not None:
        arr = np.frombuffer(rgb, dtype=np.uint8).reshape(height, stride)
        filtered = np.empty((height, 1 + stride), dtype=np.uint8)
        filtered[:, 0] = 0
        filtered[:, 1:] = arr
        raw = filtered.tobytes()
    else:
        buf = bytearray(height * (1 + stride))
        for y in range(height):
            dst = y * (1 + stride)
            buf[dst] = 0
            src = y * stride
            buf[dst + 1 : dst + 1 + stride] = rgb[src : src + stride]
        raw = bytes(buf)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    idat = zlib.compress(raw, level=6)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as f:
        f.write(PNG_SIG)
        f.write(_png_chunk(b"IHDR", ihdr))
        f.write(_png_chunk(b"IDAT", idat))
        f.write(_png_chunk(b"IEND", b""))


def _build_heatmap_lut() -> list[tuple[int, int, int]]:
    """256-entry inferno-like LUT: black -> indigo -> magenta -> red -> orange -> yellow -> white."""
    stops = [
        (0, (0, 0, 0)),
        (32, (32, 16, 96)),
        (80, (128, 24, 144)),
        (140, (220, 48, 48)),
        (200, (250, 160, 16)),
        (240, (255, 240, 120)),
        (255, (255, 255, 255)),
    ]
    lut: list[tuple[int, int, int]] = []
    for i in range(256):
        for s0, s1 in zip(stops, stops[1:]):
            if s0[0] <= i <= s1[0]:
                t = (i - s0[0]) / max(1, s1[0] - s0[0])
                r = int(round(s0[1][0] + t * (s1[1][0] - s0[1][0])))
                g = int(round(s0[1][1] + t * (s1[1][1] - s0[1][1])))
                b = int(round(s0[1][2] + t * (s1[1][2] - s0[1][2])))
                lut.append((r, g, b))
                break
    return lut


HEATMAP_LUT = _build_heatmap_lut()


def compare_images(
    rgb_a: bytes,
    rgb_b: bytes,
    width: int,
    height: int,
    threshold: int,
    gain: float,
    make_heatmap: bool,
    use_numpy: bool,
) -> tuple[float, float, int, Optional[bytes]]:
    """Return (mean_abs_diff, pct_over_thresh, max_diff, heatmap_rgb_or_none)."""
    n_pixels = width * height
    if use_numpy and np is not None:
        a = np.frombuffer(rgb_a, dtype=np.uint8).reshape(height, width, 3).astype(np.int16)
        b = np.frombuffer(rgb_b, dtype=np.uint8).reshape(height, width, 3).astype(np.int16)
        diff = np.abs(a - b)
        mean_abs = float(diff.mean())
        pix_max = diff.max(axis=2)
        pct_over = 100.0 * float((pix_max > threshold).sum()) / float(n_pixels)
        max_diff = int(pix_max.max())
        if not make_heatmap:
            return mean_abs, pct_over, max_diff, None
        scaled = np.clip((pix_max.astype(np.float32) * gain).round(), 0, 255).astype(np.uint8)
        lut = np.array(HEATMAP_LUT, dtype=np.uint8)
        heatmap = lut[scaled].tobytes()
        return mean_abs, pct_over, max_diff, heatmap

    # Pure-stdlib fallback.
    total_abs = 0
    over_count = 0
    max_diff = 0
    heatmap_buf = bytearray(n_pixels * 3) if make_heatmap else None
    lut = HEATMAP_LUT
    for i in range(n_pixels):
        idx = i * 3
        dr = abs(rgb_a[idx] - rgb_b[idx])
        dg = abs(rgb_a[idx + 1] - rgb_b[idx + 1])
        db = abs(rgb_a[idx + 2] - rgb_b[idx + 2])
        total_abs += dr + dg + db
        pm = dr if dr >= dg else dg
        if db > pm:
            pm = db
        if pm > threshold:
            over_count += 1
        if pm > max_diff:
            max_diff = pm
        if heatmap_buf is not None:
            v = int(round(pm * gain))
            if v > 255:
                v = 255
            r, g, b = lut[v]
            heatmap_buf[idx] = r
            heatmap_buf[idx + 1] = g
            heatmap_buf[idx + 2] = b

    mean_abs = total_abs / float(n_pixels * 3)
    pct_over = 100.0 * over_count / float(n_pixels)
    return mean_abs, pct_over, max_diff, bytes(heatmap_buf) if heatmap_buf is not None else None


def discover_flips(shots_dir: Path) -> tuple[list[tuple[ShotMeta, ShotMeta]], list[str]]:
    by_flip: dict[int, dict[str, ShotMeta]] = {}
    for entry in sorted(shots_dir.iterdir()):
        if not entry.is_file():
            continue
        m = SHOT_RE.match(entry.name)
        if not m:
            continue
        meta = ShotMeta(
            path=entry,
            flip=int(m.group("flip")),
            role=m.group("role"),
            window=int(m.group("win")),
            ab=m.group("ab"),
            frame=int(m.group("frame")),
        )
        by_flip.setdefault(meta.flip, {})[meta.role] = meta

    pairs: list[tuple[ShotMeta, ShotMeta]] = []
    warnings: list[str] = []
    for flip in sorted(by_flip):
        roles = by_flip[flip]
        if "before" in roles and "after" in roles:
            pairs.append((roles["before"], roles["after"]))
        else:
            missing = "after" if "before" in roles else "before"
            warnings.append(f"warning: flip {flip:04d} is missing its '{missing}' shot; skipped")
    return pairs, warnings


def flag_outliers(
    results: list[FlipResult],
    ratio_mult: float,
    mad_mult: float,
) -> tuple[float, float, float, float, float, float]:
    """Compute run medians/MADs and flag flips far above the median."""
    means = [r.mean_abs_diff for r in results]
    pcts = [r.pct_over_thresh for r in results]
    med_mean = statistics.median(means)
    med_pct = statistics.median(pcts)
    mad_mean = statistics.median([abs(x - med_mean) for x in means])
    mad_pct = statistics.median([abs(x - med_pct) for x in pcts])
    # 1.4826 scales MAD to match normal sigma; floors prevent zero-median static menus from noise.
    mean_cut = max(med_mean * ratio_mult, med_mean + mad_mult * 1.4826 * mad_mean, 2.0)
    pct_cut = max(med_pct * ratio_mult, med_pct + mad_mult * 1.4826 * mad_pct, 0.5)

    if len(results) >= 3:
        for r in results:
            reasons: list[str] = []
            if r.mean_abs_diff > mean_cut:
                reasons.append(f"mean>{mean_cut:.2f}")
            if r.pct_over_thresh > pct_cut:
                reasons.append(f"pct>{pct_cut:.2f}%")
            if reasons:
                r.flagged = True
                r.reasons = ",".join(reasons)

    return med_mean, mad_mean, mean_cut, med_pct, mad_pct, pct_cut


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Analyze before/after screenshots from KYTY_DEBUG_AB_SHOTS."
    )
    parser.add_argument("shots_dir", type=Path, help="Directory passed to KYTY_DEBUG_AB_SHOTS")
    parser.add_argument(
        "--threshold",
        type=int,
        default=16,
        help="Per-pixel max RGB channel diff threshold (0..255, default: 16)",
    )
    parser.add_argument(
        "--gain",
        type=float,
        default=4.0,
        help="Heatmap intensity multiplier before clamping to 255 (default: 4.0)",
    )
    parser.add_argument(
        "--ratio-mult",
        type=float,
        default=2.0,
        help="Flag flip if metric exceeds ratio-mult * median (default: 2.0)",
    )
    parser.add_argument(
        "--mad-mult",
        type=float,
        default=3.0,
        help="Flag flip if metric exceeds median + mad-mult * 1.4826 * MAD (default: 3.0)",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=None,
        help="Output directory for heatmap PNGs (default: <shots_dir>/heatmaps)",
    )
    parser.add_argument("--no-heatmaps", action="store_true", help="Skip writing heatmap PNGs")
    parser.add_argument("--csv", type=Path, default=None, help="Optional CSV output path")
    parser.add_argument(
        "--no-numpy", action="store_true", help="Force pure-stdlib path even if numpy is installed"
    )
    parser.add_argument(
        "--fail-on-flag",
        action="store_true",
        help="Exit with status 1 if any flip is flagged as an outlier",
    )
    args = parser.parse_args()

    if not args.shots_dir.is_dir():
        print(f"error: {args.shots_dir} is not a directory", file=sys.stderr)
        return 2

    use_numpy = (np is not None) and (not args.no_numpy)
    out_dir = args.out if args.out is not None else (args.shots_dir / "heatmaps")
    pairs, warnings = discover_flips(args.shots_dir)
    for w in warnings:
        print(w, file=sys.stderr)

    if not pairs:
        print(f"No paired flip screenshots found in {args.shots_dir}", file=sys.stderr)
        return 1

    results: list[FlipResult] = []
    for before, after in pairs:
        w1, h1, rgb1 = read_png_rgb(before.path)
        w2, h2, rgb2 = read_png_rgb(after.path)
        if (w1, h1) != (w2, h2):
            print(
                f"warning: flip {before.flip:04d} size mismatch ({w1}x{h1} vs {w2}x{h2}); skipped",
                file=sys.stderr,
            )
            continue

        mean_abs, pct_over, max_diff, heatmap_rgb = compare_images(
            rgb1,
            rgb2,
            w1,
            h1,
            threshold=args.threshold,
            gain=args.gain,
            make_heatmap=not args.no_heatmaps,
            use_numpy=use_numpy,
        )
        heatmap_path: Optional[Path] = None
        if heatmap_rgb is not None:
            heatmap_name = (
                f"flip_{before.flip:04d}_diff_win{before.window:04d}-{after.window:04d}_"
                f"{before.ab}-to-{after.ab}.png"
            )
            heatmap_path = out_dir / heatmap_name
            write_png_rgb(heatmap_path, w1, h1, heatmap_rgb)

        results.append(
            FlipResult(
                flip=before.flip,
                before=before,
                after=after,
                width=w1,
                height=h1,
                mean_abs_diff=mean_abs,
                pct_over_thresh=pct_over,
                max_diff=max_diff,
                heatmap_path=heatmap_path,
            )
        )

    if not results:
        print("No comparable flip pairs remained.", file=sys.stderr)
        return 1

    med_mean, mad_mean, mean_cut, med_pct, mad_pct, pct_cut = flag_outliers(
        results, ratio_mult=args.ratio_mult, mad_mult=args.mad_mult
    )

    backend = "numpy" if use_numpy else "stdlib"
    print(
        f"abshots: {len(results)} flips ({backend}), threshold={args.threshold}/255, "
        f"median mean_abs={med_mean:.2f} (MAD={mad_mean:.2f}, cut={mean_cut:.2f}), "
        f"median pct>{args.threshold}={med_pct:.2f}% (MAD={mad_pct:.2f}%, cut={pct_cut:.2f}%)"
    )
    if len(results) < 3:
        print("note: fewer than 3 flips; outlier flagging needs at least 3 flips for a baseline.")

    print(
        f"{'flip':>4}  {'transition':<10}  {'windows':<11}  {'frames':<15}  "
        f"{'mean_abs':>8}  {'x_med':>6}  {f'pct>{args.threshold}':>7}  {'max':>3}  status"
    )
    for r in results:
        trans = f"{r.before.ab}->{r.after.ab}"
        wins = f"{r.before.window:04d}->{r.after.window:04d}"
        frames = f"{r.before.frame}->{r.after.frame}"
        ratio = r.mean_abs_diff / med_mean if med_mean > 1e-6 else math.inf
        ratio_str = f"{ratio:5.2f}x" if math.isfinite(ratio) else "  inf "
        status = f"FLAG ({r.reasons})" if r.flagged else "ok"
        print(
            f"{r.flip:4d}  {trans:<10}  {wins:<11}  {frames:<15}  "
            f"{r.mean_abs_diff:8.2f}  {ratio_str:>6}  {r.pct_over_thresh:6.2f}%  {r.max_diff:3d}  {status}"
        )

    flagged = [r for r in results if r.flagged]
    if flagged:
        print(f"\nFlagged {len(flagged)} of {len(results)} flip(s):")
        for r in flagged:
            hm = str(r.heatmap_path) if r.heatmap_path else "(heatmaps disabled)"
            print(
                f"  flip {r.flip:04d} ({r.before.ab}->{r.after.ab}, f{r.before.frame}->f{r.after.frame}): "
                f"mean_abs={r.mean_abs_diff:.2f}, pct>{args.threshold}={r.pct_over_thresh:.2f}% [{r.reasons}] -> {hm}"
            )
    else:
        print(f"\nNo outlier flips detected across {len(results)} flip(s).")

    if args.csv is not None:
        args.csv.parent.mkdir(parents=True, exist_ok=True)
        with args.csv.open("w", newline="") as f:
            writer = csv.writer(f)
            writer.writerow(
                [
                    "flip",
                    "transition",
                    "win_before",
                    "win_after",
                    "frame_before",
                    "frame_after",
                    "width",
                    "height",
                    "mean_abs_diff",
                    "pct_over_thresh",
                    "max_diff",
                    "flagged",
                    "reasons",
                    "heatmap",
                ]
            )
            for r in results:
                writer.writerow(
                    [
                        r.flip,
                        f"{r.before.ab}->{r.after.ab}",
                        r.before.window,
                        r.after.window,
                        r.before.frame,
                        r.after.frame,
                        r.width,
                        r.height,
                        f"{r.mean_abs_diff:.4f}",
                        f"{r.pct_over_thresh:.4f}",
                        r.max_diff,
                        int(r.flagged),
                        r.reasons,
                        str(r.heatmap_path or ""),
                    ]
                )

    return 1 if (args.fail_on_flag and flagged) else 0


if __name__ == "__main__":
    raise SystemExit(main())