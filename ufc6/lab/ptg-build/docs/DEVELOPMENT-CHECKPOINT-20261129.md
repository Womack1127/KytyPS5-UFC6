# Development checkpoint — 2026-11-29

This source checkpoint preserves the accumulated local development after v0.9.94. It is not a new tested release or installer recommendation. The existing GitHub release remains separate.

## Changes preserved

- Quick actions and favorites now share a tab. Additional layouts include Top Drop Ribbon, Top Bar + Flyout, Top Bento Deck and Dynamic Octagon.
- Appearance includes scrim controls; the photo controls include movement speed and expanded help.
- UFC 6 career work adds a fighter stat editor and categorized cheat controls. Existing money/points checks retain their writable-memory validation and native dirty notification after a regression was caught by the fixture tests.
- FPV adds automatic activation options and a Hide Player Head control. **Head hiding is unfinished:** the current implementation changes near clipping, not head-mesh visibility. The expanded FPV panel also clips its lower controls in the captured Top Bar preview. Neither is represented as verified head hiding.
- UFC 4 Photo Mode/Replay sources, icon preset work, standalone Tk/WebView icon installer sources, and UFC 2/3 prompt research are preserved. Their presence does not establish full in-game support or successful installation for every game.
- The separate UFC 4 FPS diagnostic build remains opt-in via its compile definition. The readback hypothesis has not been confirmed on the affected PC.
- Multiplayer connection and Parsec fairness research remains deferred in the roadmap.

## Fresh UI previews

These images come from the current test DLL's real UI renderer with fixture data, using `python scripts/capture_checkpoint_ui.py`. They are **not new in-game captures** and do not validate game hooks. The JSON manifest beside the images records their page, layout and dimensions. No game or career save is opened by the capture script.

| Quick actions | Cheats |
| --- | --- |
| ![Quick actions](screenshots/checkpoint-20261129/actions.png) | ![Cheats](screenshots/checkpoint-20261129/cheats.png) |
| Photo | Experimental FPV controls |
| ![Photo](screenshots/checkpoint-20261129/photo.png) | ![Experimental FPV, lower controls currently clipped](screenshots/checkpoint-20261129/fpv-experimental.png) |
| Top Drop Ribbon | Top Bar + Flyout |
| ![Ribbon](screenshots/checkpoint-20261129/top-drop-ribbon.png) | ![Flyout](screenshots/checkpoint-20261129/top-bar-flyout.png) |
| Top Bento Deck | Dynamic Octagon |
| ![Bento](screenshots/checkpoint-20261129/top-bento.png) | ![Dynamic Octagon](screenshots/checkpoint-20261129/dynamic-octagon.png) |
| Appearance | Career stats (unavailable fixture values) |
| ![Appearance](screenshots/checkpoint-20261129/appearance.png) | ![Stats editor](screenshots/checkpoint-20261129/career-stats.png) |

[Settings preview](screenshots/checkpoint-20261129/settings.png) · [Icon options preview](screenshots/checkpoint-20261129/game-icons.png)

## Validation and remaining gates

- `build.ps1 -NoLobby`: passed, including the integrated UFC 4 build.
- `build-setup.ps1 -Test`: installer, rollback, diagnostics and configurator tests passed.
- UFC 4 Python suite: 13 tests passed.
- Career fixture: passed after restoring the existing money/points access and dirty tracking behavior.
- `build.ps1 -Test -NoLobby`: **not passed**. It proceeds through the native camera, replay, career and binding fixtures, then stops compiling `tests/menu_state_test.c` because it references removed `TOPBAR_ACTIONS`/`TOPBAR_FAVORITES` identifiers. Navigation assertions need to be reviewed against the merged Quick tab. Later gates have not run to completion in this checkpoint.
- Twelve current-renderer previews generated; Quick, FPV, Dynamic Octagon and Career Stats previews inspected. The Top Bar FPV clipping described above remains open.

## Optional icon assets

The local `ufc4_xbox_gnf.zip` and `ufc23_xbox_gnf.zip` packs contain game-format textures and are excluded from this public source checkpoint, along with generated per-game archives and binaries. Code can discover these optional local packs; standalone build scripts that explicitly bundle them require the developer to supply them locally. Bundled Kenney input prompt PNG packs use the existing CC0 prompt-art license; retain `src/assets/controller-prompts/License.txt` when redistributing that artwork.

Next: complete actual FPV head-mesh hiding, review its restoration on camera/fighter changes, and validate the existing UI and navigation gates before a stable release.

## Gallery correction

The initial gallery forced legacy Top Bar layout 1. It has been replaced with 26 captures from a freshly compiled test DLL; the main pages now use the actual installed Dynamic Octagon layout 11, preset 14, Parsectagon theme, rounded panels and 125% scale. Settings subpages follow the modern tab route rather than rendering obsolete standalone pages. See the [current gallery](SCREENSHOTS.md). Historical Top Bar clipping notes above refer to that legacy layout.

## Screenshot backdrop capture follow-up

The user confirmed the modern Dynamic Octagon interface with in-game screenshots, but the full-screen cage/grid backdrop was missing from the PNGs. The capture path read the frame before GPU overlay rendering and recomposed only the CPU menu raster. Overlay-inclusive screenshots now read the final GPU composition, including the scrim/grid, rather than rebuilding that composition on the CPU. Clean screenshots and startup-recognizer frames remain separate.

`python tests/run_scrim_capture_gpu.py` passed on a real Vulkan device: the clean frame's unobstructed game pixels stayed uniform, both overlay-inclusive captures contained the identical GPU backdrop outside the menu, and concurrent startup probing remained supported. The fixture uses a distinct layer name and disables implicit layers to avoid accidentally testing the installed layer. Its PNG output stays inside the isolated workspace. The production layer also compiles with warnings treated as errors. This follow-up still needs an in-game screenshot check and is not included in the original v0.9.95 installer asset.


### In-game gallery follow-up — 2026-11-30

Captured the installed UFC 6 Pro session with native PNG screenshots, including the grid scrim. Saved Quick, Live Cheats, Career Cheats, Stand-up, Grappling, Health, Photo, and Game & Launcher in `screenshots/ingame-20261130`. Seven captures were supplied by the user; Quick was captured by the screenshot helper. These replace the corresponding renderer previews in the main gallery. Remaining comparison images retain fixture labels. The runtime screenshot fix is committed separately; this gallery update does not rebuild the original v0.9.95 installer.
