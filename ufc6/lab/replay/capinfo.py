import struct
import sys
from collections import Counter
from pathlib import Path

# usage: python -I capinfo.py <capture folder>
# Checks a KYTY_FRAME_CAPTURE folder (format: src/src/graphics/frameCaptureFormat.h) without the
# emulator: header numbers, events per type, pages stored per frame, GPU progress, file sizes.
NAMES = {1: "cpu-write-pages", 2: "submit-graphics", 3: "submit-compute", 4: "flip", 5: "gpu-readback",
         7: "map-add", 8: "map-remove"}
d = Path(sys.argv[1])
m = (d / "manifest.bin").read_bytes()
assert m[:8] == b"KYTYFC25", "not a capture manifest"
(ver, page, frames, nranges, nvo, uniq, zero, nevents, neop, watched, disk, snap_ns,
 cost_ns) = struct.unpack_from("<IIIIIIQQQQQQQ", m, 8)
print(f"format v{ver}: {frames} frames, {nevents} events, {neop} eop writes, {uniq} unique pages "
      f"({zero} zero skipped), watched {watched / 2**20:.0f} MiB, {disk / 2**20:.0f} MiB on disk")
print(f"cost: snapshot {snap_ns / 1e6:.0f} ms, then {(cost_ns - snap_ns) / 1e6 / max(frames, 1):.2f} ms/frame; "
      f"{nranges} memory ranges, {nvo} display buffer sets")

ev = (d / "events.bin").read_bytes()
pos, last_seq, types, per_frame, cur = 0, 0, Counter(), [], [0, 0, 0]  # pages, submits, readbacks
progress = []
while pos + 24 <= len(ev):
    seq, typ, n, prog = struct.unpack_from("<QIIQ", ev, pos)
    pos += 24
    assert seq == last_seq + 1, f"seq gap at {seq}"
    assert pos + n <= len(ev), "truncated event"
    last_seq = seq
    types[typ] += 1
    progress.append(prog)
    if typ == 1:
        cur[0] += n // 16
    elif typ in (2, 3):
        cur[1] += 1
    elif typ == 5:
        cur[2] += 1
    elif typ == 4:
        per_frame.append(cur)
        cur = [0, 0, 0]
    pos += n
assert pos == len(ev), "trailing bytes in events.bin"
assert progress == sorted(progress), "gpu progress went backwards"
print("events: " + ", ".join(f"{NAMES.get(t, t)}={c}" for t, c in sorted(types.items())))
if per_frame:
    pages = sorted(f[0] for f in per_frame)
    subs = sorted(f[1] for f in per_frame)
    print(f"per frame: pages stored p50={pages[len(pages) // 2]} max={pages[-1]} "
          f"({pages[len(pages) // 2] * 4 / 1024:.1f} MiB p50); submits p50={subs[len(subs) // 2]}; "
          f"readbacks total={sum(f[2] for f in per_frame)}")
for f in sorted(d.iterdir()):
    print(f"  {f.name:14s} {f.stat().st_size / 2**20:9.1f} MiB")
