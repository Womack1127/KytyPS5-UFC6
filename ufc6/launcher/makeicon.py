# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

"""Draws the program icon into app.ico: the launcher's mark, as in the sidebar (ui.cpp Mark). Needs only Python.

python -I makeicon.py            sizes 16 to 256; 256 is stored as PNG, the small ones as classic 32-bit bitmaps

The colors come from brand.h, the W's shape from MARK_W in ui.cpp: change them there and run this again.
"""
import re
import struct
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
brand = (HERE / "brand.h").read_text(encoding="ascii")
RED, BLUE = (bytes.fromhex(re.search(rf"BRAND_{n}\s+0x(\w{{6}})", brand)[1]) for n in ("RED", "BLUE"))
shape = re.search(r"MARK_W\[\]\[2\] = \{(.*?)\};", (HERE / "ui.cpp").read_text(encoding="utf-8"), re.S)[1]
HALF = [(float(x), float(y)) for x, y in re.findall(r"\{\s*(\.\d+)f,\s*(\.\d+)f\s*\}", shape)]
RADIUS, CUT, SUB = .22, .12, 8          # tile corner, how far the slash leans, samples per pixel and direction


def in_tile(x, y):
    dx, dy = max(RADIUS - x, x - 1 + RADIUS, 0), max(RADIUS - y, y - 1 + RADIUS, 0)
    return dx * dx + dy * dy <= RADIUS * RADIUS


def in_w(x, y):
    x, inside = min(x, 1 - x), False    # the right half mirrors the left one
    for (x1, y1), (x2, y2) in zip(HALF, HALF[1:] + HALF[:1]):
        if (y1 > y) != (y2 > y) and x < (x2 - x1) * (y - y1) / (y2 - y1) + x1:
            inside = not inside
    return inside


def draw(s):
    """rows of (r, g, b, a), top first"""
    sub = SUB if s < 256 else 4
    rows = []
    for py in range(s):
        row = []
        for px in range(s):
            r = g = b = n = 0
            for i in range(sub * sub):
                x, y = (px + (i % sub + .5) / sub) / s, (py + (i // sub + .5) / sub) / s
                if not in_tile(x, y):
                    continue
                c = b"\xff\xff\xff" if in_w(x, y) else RED if x < .5 + CUT * (1 - 2 * y) else BLUE
                r += c[0]; g += c[1]; b += c[2]; n += 1
            row.append((round(r / n), round(g / n), round(b / n), round(255 * n / sub / sub)) if n else (0, 0, 0, 0))
        rows.append(row)
    return rows


def png(s, rows):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    raw = b"".join(b"\0" + b"".join(bytes(p) for p in row) for row in rows)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", s, s, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def bitmap(s, rows):                     # header (twice the height), rows bottom-up as BGRA, empty mask
    pixels = b"".join(bytes((b, g, r, a)) for row in reversed(rows) for r, g, b, a in row)
    mask = bytes((s + 31) // 32 * 4 * s)
    return struct.pack("<IiiHHIIiiII", 40, s, 2 * s, 1, 32, 0, len(pixels) + len(mask), 0, 0, 0, 0) + pixels + mask


sizes = [16, 24, 32, 48, 64, 256]
images = [(png if s == 256 else bitmap)(s, draw(s)) for s in sizes]
out, offset = struct.pack("<HHH", 0, 1, len(sizes)), 6 + 16 * len(sizes)
for s, image in zip(sizes, images):
    out += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(image), offset)
    offset += len(image)
(HERE / "app.ico").write_bytes(out + b"".join(images))
print("app.ico", offset, "bytes")
