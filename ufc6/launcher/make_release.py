"""Packs the extract-and-play release: publish/release/UFC6-Kyty-<ver>/ and its .zip.

python -I launcher/make_release.py [--engine path\\to\\kyty_emulator.exe] [--ver v1.0]

Takes the public launcher (launcher/UFC6-Launcher.exe, from build.cmd), the engine (default run/kyty_emulator-merge.exe),
the shader replacements, PORTHEON's patch file and the Visual C++ runtime DLLs the engine needs. No game files.
"""
import argparse
import glob
import hashlib
import os
import re
import shutil
import sys
import time
import zipfile
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8")
ROOT = Path(__file__).resolve().parents[1]
CRT = sorted(glob.glob(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Redist\MSVC\*\x64\Microsoft.VC143.CRT"))
CRT_DLLS = ["msvcp140.dll", "msvcp140_atomic_wait.dll", "msvcp140_codecvt_ids.dll", "vcruntime140.dll", "vcruntime140_1.dll"]

README = """UFC 6 on PC - KytyPS5-UFC6 {ver}
=================================

HOW TO PLAY
1. Extract this whole folder anywhere (keep the files together).
2. Double-click UFC6-Launcher.exe
3. First time only: click CHOOSE GAME and pick your UFC 6 folder (the one that has eboot.bin).
4. Click PLAY.

You need your own legally dumped copy of UFC 6 (PPSA23566, version 01.006.000). No game files are included.

FIRST LAUNCH
The first launch prepares the game's shaders from your own game files (shader_map.json says where they are;
it holds no game code) and builds the graphics pipelines as they come up, so it can stutter for a while.
The picture stays correct. From the second launch on, everything comes from the cache and runs smoothly.

PS5 PRO + DLSS (optional, NVIDIA RTX)
PS5 Pro mode upscales with NVIDIA DLSS. Put nvngx_dlss.dll in the "dlss" folder next to the launcher
(PORTHEON users: it is found automatically). Then turn on Settings > Graphics > Upscaling / PS5 Pro.

AMD GPUS
The optimized shaders now load on AMD GPUs too (tested in replay on RDNA2 integrated graphics only).

CHEATS
Cheats live in the Cheats folder in the left menu. All of them are off until you turn them on.

TROUBLE?
- Settings > Advanced shows which file or folder is missing.
- Click "Report a problem" (bottom left of the launcher). It saves a zip in the _Reports folder (PC specs,
  settings and the last game's log; your user name and PC name are taken out) and opens the GitHub issue
  page with your details filled in. Say what happened and drag the zip into it.
- Play logs are in the _Logs folder.

Source code, credits and license (GPL-2.0): https://github.com/Womack1127/KytyPS5-UFC6

CREDITS
- KytyPS5 developers and contributors, Kyty by InoriRus, and peepoxx's KytyPS5 fork: the emulator.
- PORTHEON by XAndromedaXR: the UFC 6 game patch set (portheon-patch.json), the PS5 Pro DLSS patches,
  two fight cheats, and the launcher this one is modelled on. Thank you!
- Gabo-111: Kyty-UFC5-Optimized.
Not affiliated with Sony, EA, PORTHEON or the KytyPS5 developers.
"""


def sha8(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()[:8]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", default=str(ROOT / "run" / "kyty_emulator-merge.exe"))
    ap.add_argument("--ver", default="v1.0")
    a = ap.parse_args()
    name = f"UFC6-Kyty-{a.ver}"
    out = ROOT / "publish" / "release" / name
    if out.exists() and any(p.name.startswith("_") for p in out.iterdir()):   # someone played from it: keep it
        out.rename(out.with_name(f"{name}-played-{time.strftime('%Y%m%d_%H%M%S')}"))
    elif out.exists():
        shutil.rmtree(out)
    (out / "shaders").mkdir(parents=True)
    (out / "dlss").mkdir()
    assert CRT, "Visual C++ redistributable folder not found"
    files = {
        "UFC6-Launcher.exe": ROOT / "launcher" / "UFC6-Launcher.exe",
        "kyty_emulator.exe": Path(a.engine),
        "libwinpthread-1.dll": ROOT / "run" / "libwinpthread-1.dll",
        "portheon-patch.json": ROOT / "run" / "portheon-patch.json",
        "LICENSE.txt": ROOT / "src" / "LICENSE",
        "shader_map.json": ROOT / "lab" / "shadermap" / "shader_map.json",   # code-free: offsets + digests only
    }
    files.update({d: Path(CRT[-1]) / d for d in CRT_DLLS})
    for dst, src in files.items():
        shutil.copy2(src, out / dst)
    # The compiler keeps source paths (assert/log file names) in the engine: same-length swap of the user folder.
    exe = out / "kyty_emulator.exe"
    data, n = re.subn(rb"(?i)([\\/]Users[\\/]+)" + re.escape(Path.home().name.encode()) + rb"(?=[\\/])",
                      lambda m: m.group(1) + b"User".ljust(len(Path.home().name), b"_")[:len(Path.home().name)],
                      exe.read_bytes())
    exe.write_bytes(data)
    print(f"engine: {n} build paths anonymized")
    # study5 set + AMD _iface_ copies with .meta (required_subgroup / wave-agnostic); NVIDIA loads the same 58 as before
    rep = ROOT / "lab" / "amd-audit" / "replace-amd3"
    spv = sorted(rep.glob("*.spv"))
    for f in spv + sorted(rep.glob("*.meta")):
        shutil.copy2(f, out / "shaders" / f.name)
    (out / "dlss" / "PUT nvngx_dlss.dll HERE.txt").write_bytes(
        b"Copy NVIDIA's nvngx_dlss.dll into this folder to use PS5 Pro + DLSS (RTX graphics cards).\r\n")
    (out / "README.txt").write_bytes(README.format(ver=a.ver).replace("\n", "\r\n").encode("utf-8"))

    # nothing personal may ship: the user folder name, or the PC name
    bad = re.compile(rb"(?i)[\\/]users[\\/]+" + re.escape(Path.home().name.encode()) + rb"\b|" +
                     re.escape(os.environ.get("COMPUTERNAME", "?").encode()))
    for f in out.rglob("*"):
        if f.is_file() and bad.search(f.read_bytes()):
            sys.exit(f"PERSONAL DATA LEFT IN {f}")

    z = out.parent / f"{name}.zip"
    with zipfile.ZipFile(z, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for f in sorted(out.rglob("*")):
            if f.is_file():
                zf.write(f, f"{name}/{f.relative_to(out).as_posix()}")
    print(f"{out}  ({len(list(out.rglob('*.*')))} files, {len(spv)} shaders)")
    print(f"{z}  {z.stat().st_size / 1e6:.1f} MB")
    print("engine", sha8(out / "kyty_emulator.exe"), " launcher", sha8(out / "UFC6-Launcher.exe"))


if __name__ == "__main__":
    main()
