# KytyPS5-UFC6: who made what

KytyPS5-UFC6 is made by **Womack1127**: https://github.com/Womack1127/KytyPS5-UFC6

Copyright (C) 2026 Womack1127, for the work listed under "By Womack1127". Everything here is free software under the
GNU General Public License, version 2 (`LICENSE`), without any warranty. Parts by others stay theirs, under their own
licenses.

## By Womack1127

- **Multi-thread rendering** and the other per-draw speedups, frame capture and replay, crash and freeze reports.
- **NVIDIA DLSS frame generation and Reflex, AMD FSR frame generation**, menus and HUD that stay sharp with either, the
  low latency mode, the faster screen copy, the menu in the game.
- **UFC 6 fixes** for crashes, freezes, pictures and older game versions, and the AMD fixes.
- **The faster shaders** (`shaders` in a release, for NVIDIA and AMD) and the shader map.
- **The launcher**: settings for each PC, updates, problem reports, controller options, cheats table and its tools.

Each source file says at its top whether it is new here or a changed file of someone else's. Source files with no such
notice are unchanged KytyPS5 files. Files that cannot hold one (shader binaries, JSON) and the `ufc6/lab` folder are
covered by this list.

## By others

- **KytyPS5** and its contributors: the emulator; some of its later fixes, by nmzik and Senaxx, were brought over (each
  names its commit in the code). **Kyty** by InoriRus (MIT, `LICENSES/Kyty-MIT.txt`): where it began.
- **peepoxx**: the KytyPS5 fork this one starts from.
- **PORTHEON** by XAndromedaXR (GPL-2.0): in the engine, most of the DLSS and AMD FSR upscaling code (`dlss.*`, `fsr.*`,
  parts of `renderPssr.cpp`), the second local player and some PS5 Pro mode fixes, from the PORTHEON 7.1 patch; in the
  launcher, the game patch set `portheon-patch.json`, the DLSS patch rows and two fight cheats.
- **Gabo-111** (Kyty-UFC5-Optimized): idle buffer cleanup, shadow interval, sampler options.
- **thyaguster**: the Parsectagon overlay in the releases (GPL-2.0). **Danteh3-lab**: speed patch addresses for older
  game versions.
- Libraries in `3rdparty`, and NVIDIA's and AMD's own files, have their own licenses.

## If you use this in your own project

The GPL lets you, also in a launcher or package of your own. It asks you to:

1. keep the copyright notices in the files and this file,
2. say that you changed something, and when,
3. give everyone who gets your build its complete source code, under the same license,
4. **keep the announcement at the start on the screen** (GPL-2.0, section 2 c). This program takes input while it runs and
   shows an announcement each time it starts (`ShowIntro` in `src/graphics/presentation/systemOverlay.cpp`). A changed
   version has to show one as well, at the start and where the player sees it, with: the copyright notice (Copyright (C)
   2026 Womack1127 and the KytyPS5 contributors), that there is no warranty, that it may be passed on under the GPL-2.0,
   and how to read the license. Its wording and look are yours to choose. We do not regard a line in a log file, or a menu
   row the player has to open, as that announcement.

The copyright holders can act against copies that do not follow the license.

Please also name KytyPS5-UFC6 by Womack1127 and the Dynasty Team where your players see it: on the download page, in the
app and in posts about the features that come from here. This last part is a request; points 1 to 4 are the license.
