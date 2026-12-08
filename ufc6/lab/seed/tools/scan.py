import json
import os
import struct
import sys

import numpy as np

# usage: python -I scan.py <journal.shaders> <out.json> <file-or-dir>...
# Finds where each journal shader's guest code sits in the game's files: a 32-byte slice of the code
# (bytes 64..96) is searched at every byte offset (8 uint64 views per chunk), then the whole code is
# compared at the hit. Writes {hash: [[file, offset, full_match], ...]}.
journal, out_path, targets = sys.argv[1], sys.argv[2], sys.argv[3:]
blob = open(journal, "rb").read()
assert blob[:8] == b"KYTYSHDR"
ver, keylen = struct.unpack_from("<II", blob, 8)
off = 16 + keylen
codes = {}
while off + 12 <= len(blob):
    n, _ = struct.unpack_from("<IQ", blob, off)
    off += 12
    body = blob[off:off + n]
    off += n
    stage, h = struct.unpack_from("<IQ", body, 0)
    count = struct.unpack_from("<I", body, 4 + 8 + 16)[0]
    code = body[4 + 8 + 16 + 4:4 + 8 + 16 + 4 + count * 4]
    codes.setdefault(h, (stage, code))
needles = {}
short = 0
for h, (stage, code) in codes.items():
    if len(code) < 96:
        short += 1
        continue
    needles.setdefault(struct.unpack_from("<Q", code, 64)[0], []).append(h)
keys = np.array(sorted(needles), dtype=np.uint64)
lut = np.zeros(1 << 24, dtype=bool)
lut[(keys & np.uint64(0xFFFFFF)).astype(np.int64)] = True
print(f"journal v{ver}: {len(codes)} shaders, {len(needles)} keys, {short} too short", flush=True)

files = []
for t in targets:
    if os.path.isdir(t):
        for r, _, fs in os.walk(t):
            files += [os.path.join(r, f) for f in fs]
    else:
        files.append(t)
files.sort()

CH = 256 << 20
hits = {}
for path in files:
    found = 0
    with open(path, "rb") as f:
        base = 0
        tail = b""
        while True:
            chunk = f.read(CH)
            if not chunk:
                break
            data = tail + chunk
            start = base - len(tail)
            arr = np.frombuffer(data, dtype=np.uint8)
            for k in range(4):
                usable = (len(data) - k) // 4
                if usable <= 0:
                    continue
                # Prefilter: the low 24 bits of code[64:68] in a 16 MB table, then the whole 8-byte key.
                v32 = np.frombuffer(data, dtype=np.uint32, count=usable, offset=k)
                cand = k + np.nonzero(lut[v32 & 0xFFFFFF])[0] * 4  # positions of code[64]
                cand = cand[cand + 8 <= len(data)]
                if len(cand) == 0:
                    continue
                view = np.zeros(len(cand), dtype=np.uint64)
                for b in range(8):
                    view |= arr[cand + b].astype(np.uint64) << np.uint64(8 * b)
                idx = np.searchsorted(keys, view)
                idx[idx == len(keys)] = 0
                for i in np.nonzero(keys[idx] == view)[0]:
                    pos = int(cand[i])  # position of code[64]
                    for h in needles[int(view[i])]:
                        code = codes[h][1]
                        cstart = pos - 64
                        full = False
                        if cstart >= 0 and data[cstart:cstart + len(code)] == code:
                            full = True
                        elif data[pos:pos + 32] != code[64:96]:
                            continue
                        hits.setdefault(h, set()).add((os.path.relpath(path, targets[0]) if os.path.isdir(targets[0]) else path,
                                                       start + cstart, full))
                        found += 1
            tail = data[-(CH // 64):] if len(data) > CH // 64 else data
            base += len(chunk)
    if found:
        print(f"{found:6d} hits  {path}", flush=True)
full_found = {h for h, v in hits.items() if any(x[2] for x in v)}
print(f"found {len(hits)} of {len(codes)} shaders ({len(full_found)} with the whole code in one piece)", flush=True)
json.dump({f"{h:016x}": sorted(v) for h, v in hits.items()}, open(out_path, "w"), indent=0)
