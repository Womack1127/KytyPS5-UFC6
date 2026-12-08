"""Builds the AMD replacement set from a 3090 game log (python -I make_amd_set.py LOG REPLACE_DIR OUT_DIR).

A 3090 log line "shader-replace: <hash> translation <t> (exact) -> <file> iface <iface> subgroup <n>"
names each loaded replacement's interface hash, which does not depend on the host subgroup size.
OUT_DIR gets every REPLACE_DIR file unchanged plus, per logged compute replacement,
<hash>_iface_<iface>.spv and a .meta with required_subgroup=32: AMD RDNA then loads it through the
iface key and runs it at 32 lanes, as on NVIDIA. Pixel shaders get no .meta (non-NVIDIA skips them).
"""
import re
import shutil
import sys
from pathlib import Path

LINE = re.compile(r"shader-replace: ([0-9a-f]{16}) translation [0-9a-f]{16} \(exact\) -> (\S+\.spv) iface ([0-9a-f]{16})")
GLCOMPUTE = 5  # SPIR-V ExecutionModel


def execution_model(spv: bytes) -> int:
    words = memoryview(spv).cast("I")
    i = 5
    while i < len(words):
        op, count = words[i] & 0xFFFF, words[i] >> 16
        if op == 15:  # OpEntryPoint
            return words[i + 1]
        i += max(count, 1)
    return -1


def main(log: str, replace_dir: str, out_dir: str) -> None:
    src, out = Path(replace_dir), Path(out_dir)
    if out.exists():
        sys.exit(f"{out} exists; remove it first")
    shutil.copytree(src, out)
    seen = {}
    for line in Path(log).read_text(errors="replace").splitlines():
        m = LINE.search(line)
        if m:
            seen[m.group(2)] = (m.group(1), m.group(3))
    compute = pixel = 0
    for name, (shader, iface) in sorted(seen.items()):
        data = (src / name).read_bytes()
        target = out / f"{shader}_iface_{iface}.spv"
        target.write_bytes(data)
        if execution_model(data) == GLCOMPUTE:
            target.with_suffix(".meta").write_bytes(b"required_subgroup=32\r\n")
            compute += 1
        else:
            pixel += 1
    print(f"{len(seen)} logged replacements: {compute} compute with .meta, {pixel} non-compute without")
    missing = sorted(p.name for p in src.glob("*.spv") if "_iface_" not in p.name and p.name not in seen)
    if missing:
        print(f"{len(missing)} files not in the log (never loaded that run): " + ", ".join(missing))


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
