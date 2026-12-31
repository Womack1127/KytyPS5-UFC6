# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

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

README = """{brand} - UFC 6 on PC, KytyPS5-UFC6 {ver}
=====================================================

HOW TO PLAY
1. Extract this whole folder anywhere (keep the files together).
2. Double-click UFC6-Launcher.exe
3. First time only: click CHOOSE GAME and pick your UFC 6 folder (the one that has eboot.bin).
   Experimental: if your game is one packed .zar file (ZArchive) instead of a folder, choose it under
   Settings > Advanced > ".zar file...". The game then runs straight from that file, without unpacking it.
   Nobody has played UFC 6 this way yet, so please tell us how it goes.
4. Click PLAY.

You need your own legally dumped copy of UFC 6 (PPSA23566, version 01.006.000). No game files are included.
Versions 01.004.000 and 01.005.000 are meant to work as well: the launcher and the engine look for the game's code
where it is in your version. What they do not find is left out (so far the cheats Infinite stamina and No damage).
Thanks to Danteh3-lab (github.com/Danteh3-lab/kytyps5-2player-patch) for the 01.004/01.005 speed patch addresses.
Your CPU needs AVX2 (Intel Haswell / AMD Ryzen or newer); the launcher tells you if it is missing.

NEW IN 1.3.6 (hotfix for 1.3.5)
- Fixed: after one crash, every following start could crash too (the automatic crash report run did not work
  with Multi-thread rendering). After a crash the launcher now tells you, offers "Report a problem" and asks
  whether the next run should be a crash report run.

NEW IN 1.3.5
- Faster fights: two extra CPU threads now prepare part of each frame (Settings > Graphics > Multi-thread rendering,
  on by default; needs 6 or more CPU cores), plus many smaller engine speedups. Our test fight, both releases on the
  same PC: 56.9 FPS against 54.8 in 1.3.4, frames slower than 20 ms down from 13% to 5%, and hitches over 25 ms down
  from 30 to 11. Turn Multi-thread rendering off if the game crashes.
- Two new options for less controller lag, both off by default: Settings > Controls > Faster controller reading
  (game version 01.006 only) and Settings > Graphics > Faster screen copy (may cost up to 0.5 FPS).
- Crash fixes: a crash on Windows 11 26H2, a crash on 4-core CPUs, a freeze in ray-traced menus, two crashes with
  AMD FSR frame generation, and game folders without title information now start.
- If Windows has too little memory left for the game (RAM + paging file), the launcher says so before it starts.
- Extra logs and Crash report mode (Settings > Advanced): see TROUBLE? below.
- The first launch after updating builds the shaders again once.

FIRST LAUNCH
The first launch prepares the game's shaders from your own game files (shader_map.json says where they are;
it holds no game code) and builds the graphics pipelines as they come up, so it can stutter for a while.
The picture stays correct. From the second launch on, everything comes from the cache and runs smoothly.

IN THE GAME
Esc opens a small menu over the game: back to the game, a few settings, and Quit game. Move the mouse and its
button shows at the top right; on a controller, hold LB + RB and press Start. Quit game, Alt+F4 and the
window's X all close the game cleanly, after a save that is being written. F2 shows the FPS, F11 is fullscreen.

CONTROLS
The launcher's Controls page shows which key, mouse button or controller button presses which button of the
PS5 pad, and lets you change each one: click a row and press the key, or pick the controller button from the
list. If another control already has it, the two swap. "Reset to default" brings the usual layout back.
Changes apply at the next start of the game. Not changeable: Esc, F1, F2, F3, F7, F9 and F11 (the engine's own
keys) and the controller's sticks. F7 in the game lets the mouse move the right stick.

UPDATES
From v1.3.2 on, the launcher checks GitHub for a newer release when it starts and shows what changed.
Click Update (or the "Update to ..." button) and it downloads the new version, copies it over this folder and
opens again. Your settings, saves, shader cache and DLSS file stay.

PS5 PRO + DLSS (optional, NVIDIA RTX)
PS5 Pro mode upscales with NVIDIA DLSS, which needs NVIDIA's nvngx_dlss.dll in the "dlss" folder next to the
launcher. The launcher gets it for you: choose "PS5 Pro + DLSS" in Settings > Graphics > Upscaling / PS5 Pro
and say Yes, or press GET DLSS on the Home page. It comes from NVIDIA's own GitHub (github.com/NVIDIA/DLSS,
about 60 MB) and is not included here, because it is NVIDIA's file. PORTHEON users: it is found automatically.

PS5 PRO + FSR (optional, any graphics card)
PS5 Pro mode can upscale with AMD FSR instead. AMD's software picks the newest FSR version for your card (FSR 4
also on some older Radeon cards). If FSR is slow there, set Settings > Graphics > FSR version to FSR 3. AMD's
runtime is included in the "fsr" folder. Choose "PS5 Pro + FSR" in Settings > Graphics > Upscaling / PS5 Pro.

TWO PLAYERS ON ONE PC (optional, experimental)
Connect both controllers, then turn on Settings > Controls > Two players. The second controller is player 2.
Keyboard against controller: set "Player 1 plays with" below it to Keyboard. If a controller goes off in a game, connect
it again: it goes back to its player. Only player 1's controller can open the emulator's menu (LB + RB + Start).
The wrong one is player 1? Press Esc in the game and choose "Swap players 1 and 2". Or turn both controllers off, wait
15 seconds without pressing a key, and turn on the one for player 1 first.

LOW LATENCY (optional, experimental)
Settings > Graphics > Low latency limits how far the game runs ahead of the screen. With NVIDIA's Streamline
files in the dlss folder (see NVIDIA FRAME GENERATION below) it also uses NVIDIA Reflex.

FRAME GENERATION (optional, needs PS5 Pro mode and a 120 Hz+ screen)
AMD FSR frame generation adds a generated frame between real ones, e.g. 60 real to 120 shown, on any
graphics card (FSR 4 frame generation on Radeon RX 9000 with Windows 11, FSR 3.1 on other cards). AMD's
runtime is included in the "fsr" folder. Turn on Settings > Graphics > Frame
generation and pick "AMD FSR". Menus, HUD and text that stand still are kept out of the generated frames.

NVIDIA FRAME GENERATION (optional, RTX 40/50; RTX 20/30 experimental with MFG Unlocker)
NVIDIA DLSS frame generation runs through NVIDIA Streamline. NVIDIA's files are not included, and the
launcher gets them for you:
1. In Settings > Graphics > Frame generation, pick "NVIDIA" (PS5 Pro mode must be on).
2. Say Yes when the launcher asks, or click "Download (NVIDIA)" there. It downloads NVIDIA's Streamline
   package 2.14.16 from NVIDIA's own GitHub (about 280 MB, once), checks that it is NVIDIA's, and puts the
   files it needs into the dlss folder, with NVIDIA's license texts.
3. By hand instead: get streamline-sdk-v2.14.16.zip from github.com/NVIDIA-RTX/Streamline/releases (not the
   arm64 ones) and copy these files from its bin\\x64 folder into the dlss folder:
   sl.interposer.dll, sl.common.dll, sl.dlss_g.dll, sl.reflex.dll, sl.pcl.dll, nvngx_dlssg.dll,
   NvLowLatencyVk.dll (nvngx_dlss.dll from the same folder also gives you the DLSS upscaler).
4. RTX 20/30 only (experimental): click "Get MFG Unlocker", download MFGUnlocker-vX.Y.Z.zip and copy
   MFGUnlocker.dll into the dlss folder. Do not rename it. Turn on Hardware-accelerated GPU scheduling in
   Windows Settings > System > Display > Graphics, and use NVIDIA driver R580 or newer.
   MFG Unlocker is made by dashdogy and is not part of this release. RTX 40/50 need nothing more.
The launcher shows which files are still missing. If NVIDIA frame generation cannot start, the game
runs without it (the play log says why).
In game, F2 shows the performance overlay: with frame generation on, a line under the frame rate shows
the frames shown and the real ones, or that frame generation is not running.

AMD GPUS
The optimized shaders now load on AMD GPUs too (tested in replay on RDNA2 integrated graphics only).
On Radeon RX 6000 cards one of them, which crashed AMD's shader compiler in the intro videos, is left out.
Multi-thread rendering is new and untested on AMD cards: if the game crashes, turn it off first.
If your game is stuck at 30 FPS, try Settings > Graphics > Faster screen copy.
{amd_note}
G-SYNC AND FREESYNC SCREENS
There is nothing to turn on in the launcher. Its defaults already fit such a screen: the game is capped at 60 FPS and
each finished picture is shown at once (Settings > Display: 60 FPS, Mailbox, Fullscreen). What you have to do:
turn G-Sync or FreeSync on in your graphics driver and in the screen's own menu, and set the screen's high refresh
rate in Windows. We could not check this on such a screen yet. If the picture tears or stutters, try Fifo in place of
Mailbox and tell us which one was better.

PARSECTAGON ONLINE (overlay by thyaguster)
The Parsectagon overlay is included: Casual, Ranked and Championship online lobbies, blood presets, rulesets
and more. It is off until you turn on Settings > Game > Online mode (Parsectagon). Then press F10 in game. Online mode
also turns on Two players: your guest's controller is player 2. Turn your own controller on before your guest joins.
If your guest became player 1 all the same: press Esc in the game and choose "Swap players 1 and 2".
Its fight speed key is F12 here, because F2 is our fps overlay. "Online lobby" on the launcher's Home page opens
parsectagon.cc. Source and license (GPL-2.0): https://github.com/thyaguster/ufc6-parsectagon-overlay

CHEATS
Cheats live in the Cheats folder in the left menu. All of them are off until you turn them on.

TROUBLE?
- Settings > Advanced shows which file or folder is missing.
- Click "Report a problem" (bottom left of the launcher). It saves a zip in the _Reports folder (PC specs,
  settings and the last game's log; your user name and PC name are taken out) and opens the GitHub issue
  page with your details filled in. Say what happened and drag the zip into it.
- After a crash the launcher's Home page says which setting to turn off next (first Multi-thread rendering, then
  frame generation, then the upscaler, and so on). Change one thing at a time and play again.
- Play logs are in the _Logs folder.
- Settings > Advanced > Extra logs and Crash report mode (both off by default). Extra logs writes much more to the play
  log (frame pacing, each step of a frame, stuck GPU work, FSR and frame generation checks). Crash report mode makes the
  log name the exact GPU step of a crash, but costs about a third of the FPS in fights and turns Multi-thread rendering
  off. After a crash the launcher tells you, offers "Report a problem", and asks whether the next run should be a
  crash report run (that run only; your settings stay as they are).

Source code, credits and license (GPL-2.0): https://github.com/Womack1127/KytyPS5-UFC6

CREDITS
- KytyPS5 developers and contributors, Kyty by InoriRus, and peepoxx's KytyPS5 fork: the emulator.
- PORTHEON by XAndromedaXR: the UFC 6 game patch set (portheon-patch.json), the PS5 Pro DLSS patches,
  two fight cheats, and the launcher design this one started from. Thank you!
- Gabo-111: Kyty-UFC5-Optimized.
- thyaguster: the Parsectagon overlay and online lobbies (GPL-2.0, LICENSE-Parsectagon-Overlay.txt).
- AMD FidelityFX (FSR SDK 2.4.0): the upscaler and frame generation runtime in the fsr folder
  (MIT license: the LICENSE file in that folder).
Not affiliated with Sony, EA, PORTHEON or the KytyPS5 developers.
"""

# --amd: the AMD build. Its shaders folder holds AMD versions of the optimized shaders (lab\amd-audit\replace-amd4,
# Gemini's amd-shaders 01-08: 64-lane rewrites and per-GPU .meta; loaded on AMD through the _iface_ names).
# Every AMD build is a testing build (the user, 2026-12-12) until real Radeon cards play full sessions with it.
AMD_NOTE = """THIS IS A TESTING BUILD, like every AMD version for now. It may still crash or freeze.
Its optimized shaders were rewritten for AMD GPUs (64-lane waves). On NVIDIA cards use the main zip.
The Mailbox setting (low lag, no tearing) needs a newer AMD driver on Radeon cards. With an older one it works like
VSync (Fifo).
Fixed in earlier versions: two crashes in AMD's driver (amdvlk64.dll), and two problems that could make the game
freeze while loading the first 3D scene.
New in 1.3.5: two places that could crash with AMD FSR frame generation are fixed (when the picture size changes
during play, and when the window closes or changes size). We are not sure yet that these were the crash players saw:
if it still crashes, turn on Crash report mode and send the log.
Known problem: on an RX 6700 XT the graphics card can still stop responding now and then, which closes the game.
The cause is not known yet. This build writes more about it to the log, so please send a report if it happens.
If it crashes or freezes, use "Report a problem" in the launcher and tell us your card and how far you got.
"""


def sha8(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()[:8]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", default=str(ROOT / "run" / "kyty_emulator-merge.exe"))
    ap.add_argument("--ver", default="v1.0")
    ap.add_argument("--amd", action="store_true", help="AMD build: replace-amd4 shaders, -AMD name")
    ap.add_argument("--testing", type=int, default=0, help="with --amd: test build number, name -AMD-testing<n>")
    a = ap.parse_args()
    # version.txt: the launcher compares only the three numbers, so a test build gets the next full release
    suffix = ("-AMD" + (f"-testing{a.testing}" if a.testing else "")) if a.amd else ""
    name = f"UFC6-Kyty-{a.ver}" + suffix
    out = ROOT / "publish" / "release" / name
    if out.exists() and any(p.name.startswith("_") for p in out.iterdir()):   # someone played from it: keep it
        out.rename(out.with_name(f"{name}-played-{time.strftime('%Y%m%d_%H%M%S')}"))
    elif out.exists():
        shutil.rmtree(out)
    (out / "shaders").mkdir(parents=True)
    (out / "dlss").mkdir()
    shutil.copytree(ROOT / "launcher" / "fsr-runtime", out / "fsr")   # AMD's signed FSR runtime + MIT license
    assert CRT, "Visual C++ redistributable folder not found"
    files = {
        "UFC6-Launcher.exe": ROOT / "launcher" / "UFC6-Launcher.exe",
        "kyty_emulator.exe": Path(a.engine),
        "libwinpthread-1.dll": ROOT / "run" / "libwinpthread-1.dll",
        "portheon-patch.json": ROOT / "run" / "portheon-patch.json",
        "LICENSE.txt": ROOT / "src" / "LICENSE",
        "NOTICE.txt": ROOT / "src" / "NOTICE.md",   # who made what
        "shader_map.json": ROOT / "lab" / "shadermap" / "shader_map.json",   # code-free: offsets + digests only
    }
    files.update({d: Path(CRT[-1]) / d for d in CRT_DLLS})
    for dst, src in files.items():
        shutil.copy2(src, out / dst)
    # Parsectagon overlay (thyaguster, GPL-2.0, shipped with his OK: credit + logo), laid out like his
    # installer's "Clean Kyty" install: our pthread runtime renamed, his bridge in its place.
    ptg = ROOT / "launcher" / "parsectagon-overlay"
    (out / "libwinpthread-1.dll").rename(out / "ufc6_pthread_original.dll")
    for f in ptg.iterdir():
        shutil.copy2(f, out / f.name)
    shutil.copy2(ROOT / "launcher" / "parsectagon.png", out / "parsectagon.png")
    # The compiler keeps source paths (assert/log file names) in the engine: same-length swap of the user folder.
    exe = out / "kyty_emulator.exe"
    data, n = re.subn(rb"(?i)([\\/]Users[\\/]+)" + re.escape(Path.home().name.encode()) + rb"(?=[\\/])",
                      lambda m: m.group(1) + b"User".ljust(len(Path.home().name), b"_")[:len(Path.home().name)],
                      exe.read_bytes())
    exe.write_bytes(data)
    print(f"engine: {n} build paths anonymized")
    # study5 set + AMD _iface_ copies with .meta (required_subgroup / wave-agnostic); NVIDIA loads the same 58 as before
    rep = ROOT / "lab" / "amd-audit" / ("replace-amd4" if a.amd else "replace-amd3")
    # 11699e14 (our fight-shorts cloth shader) stays out: it can hang the GPU at random (frame-225 hang, HANDOFF
    # 2026-12-09), with or without OPT3; the game's own translation runs at the same frame rate.
    skip = lambda f: f.name.startswith("11699e14b6c65766")
    spv = sorted(f for f in rep.glob("*.spv") if not skip(f))
    for f in spv + sorted(f for f in rep.glob("*.meta") if not skip(f)):
        shutil.copy2(f, out / "shaders" / f.name)
    (out / "dlss" / "PUT nvngx_dlss.dll HERE.txt").write_bytes(
        b"PS5 Pro + DLSS (RTX graphics cards) needs NVIDIA's nvngx_dlss.dll here. The launcher gets it for you:\r\n"
        b"choose PS5 Pro + DLSS in Settings > Graphics and say Yes, or press GET DLSS on the Home page.\r\n"
        b"NVIDIA frame generation also needs NVIDIA's Streamline files here. The launcher gets those too, when\r\n"
        b"you choose NVIDIA under Settings > Graphics > Frame generation. See README.txt.\r\n")
    brand = re.search(r'BRAND_NAME\s+L"([^"]+)"', (ROOT / "launcher" / "brand.h").read_text(encoding="ascii"))[1]
    readme = README.format(brand=brand, ver=a.ver, amd_note=AMD_NOTE if a.amd else "")
    if a.amd:   # the AMD set has its own note; the main build's AMD lines do not apply to it
        main_amd = ("The optimized shaders now load on AMD GPUs too (tested in replay on RDNA2 integrated graphics only).\n"
                    "On Radeon RX 6000 cards one of them, which crashed AMD's shader compiler in the intro videos, is left out.\n")
        assert main_amd in readme
        readme = readme.replace(main_amd, "")
        readme = "AMD TESTING BUILD - not a finished release, see AMD GPUS below\n\n" + readme
    (out / "README.txt").write_bytes(readme.replace("\n", "\r\n").encode("utf-8"))
    # the launcher checks GitHub for a newer release only when this file is present (ui.cpp StartUpdateCheck)
    (out / "version.txt").write_bytes((a.ver + suffix + "\r\n").encode())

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
