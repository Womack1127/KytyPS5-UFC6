# Womack Launcher — Design Note

The name, its short form and the two brand colors are set in `brand.h` (window, dialogs, exe details, in-game overlay, release README). `makeicon.py` draws `app.ico` from the same colors and the W in `ui.cpp`.

## 1. Screen & Tab Layout
- **Sidebar (`220px` DPI-scaled):** Brand mark and name (`WOMACK · Launcher for UFC 6`), **Launcher** section (`Home`, `Settings` with red alert dot when a required path is missing), **Cheats** section (`Training`, `Career`, `Economy`, `Fight`, `Moves` with live active counts), and version/mode footer.
- **Home (`--demo 5`):**
  - Full-bleed **Hero Banner (`248px`)** loading `<gameDir>\sce_sys\pic1.png` -> `pic0.png` -> `icon0.png` (plus `.jpg` fallbacks) at runtime via GDI+ with a multi-stop dark scrim; falls back to a procedural dark obsidian + crimson octagon backdrop when art is absent. Never embeds game art.
  - Primary **PLAY** CTA button (`196x50px`) paired with the active preset summary line (e.g. `High · PS5 Pro · DLSS Quality · 1440p · 60 FPS · Fullscreen`), live running/connected status pill, and disabled state + inline error banner if a required path is invalid.
  - **Three overview cards:** Last Session (timestamp, last log filename, `Open log`, `Logs folder`), Graphics Profile (active preset, shadows/crowd readout, `Graphics settings`), and Cheats (active/armed count, connection status, `Manage cheats`), plus a Quick Settings tab shortcut bar.
- **Settings (`--demo 6..12`):** Sticky 6-tab bar (**Display**, **Graphics**, **Audio**, **Controls**, **Game**, **Advanced**) with `Restore tab` and `Restore all` buttons.
  - **Graphics** leads with a **Low / Medium / High / Ultra / Custom** preset bar; editing any preset-controlled option automatically switches the badge to `Custom`. Includes a disabled `FSR 3 (coming)` segment beside `Off` and `PS5 Pro + DLSS`.
  - **Advanced** shows **Installation Paths** (`Emulator run folder`, `Game folder`, `DLSS folder`, `Optimized shaders folder`) with live validation badges, `Browse...` (`IFileOpenDialog`), and `Auto-detect defaults`. Below it, **Engine & Diagnostics** starts **collapsed by default** (`--demo 11` collapsed, `--demo 12` expanded) behind an amber warning banner.
- **Cheats (`--demo 0..4`):** Same palette while leaving `core.c` / `core.h` and `--script` automation completely untouched.

## 2. Color & Typography
- **Surfaces:** `#0A0E17` (chrome/sidebar), `#0F1420` (viewport), `#161D2C` (cards), `#1F283A` (hover), `#2A354B` (active segments), `#222C3F` / `#36445F` (borders).
- **Accents & Status:** `#2F6FED` / `#5B93FF` (blue corner: primary buttons & active indicators), `#E8434B` (red corner: only in the mark, the PLAY button's slash and the hero), `#2ED573` (connected/valid), `#F5A623` (Experimental badge & warnings), `#FF4757` (missing path errors), `#58A6FF` (info / PORTHEON).
- **Typography:** ClearType `Segoe UI` / `Segoe UI Semibold` across 9 DPI-scaled sizes (`32px` Hero, `20px` Title, `15px` Play CTA, `14px` Setting Name, `13px` Body, `12px` Section, `11px` Small/Badges) + `Segoe MDL2 Assets` icons.

## 3. Setting-to-Backend Mapping

| Tab | Setting | Registry Key (`launch.*`) | Target (CLI Flag / Env Var / Patch Mod) | Experimental | Source |
| :--- | :--- | :--- | :--- | :--- | :--- |
| Display | Display mode | `window` | `--fullscreen` (when 0) | No | `[verified]` `launch.c:219`, `emulator_help.txt:26` |
| Display | Window size | `winsize` | `--screen-width` / `--screen-height` (when windowed) | No | `[verified]` `launch.c:214,216`, `emulator_help.txt:10-11` |
| Display | Output resolution | `output` | Patch `NATIVE_ROW` + `ScaleHex` `8BB59807` | No | `[verified]` `launch.c:94-100,129` |
| Display | Render resolution | `res` | Patch `Render scale (fixed)` `DispHex()` | No | `[verified]` `launch.c:64-69,136-140` |
| Display | Frame-rate cap | `fps` | Env `KYTY_DEBUG_FRAME_LIMIT_MS=16.668` or unset | No | `[verified]` `launch.c:192` |
| Display | VSync / Present mode | `present` | `--present-mode Mailbox\|Fifo\|Immediate` | **Yes** | `[verified]` `emulator_help.txt:23` |
| Display | HDR10 output | `hdr` | `--hdr` | **Yes** | `[verified]` `emulator_help.txt:27` |
| Display | GPU adapter | `gpu` | `--gpu <index>` (omitted on Auto) | **Yes** | `[verified]` `emulator_help.txt:25`; DXGI-to-Vulkan index order is `[guess]` |
| Graphics | Upscaling / PS5 Pro | `pro` | Env `KYTY_TRINITY_MODE`, `KYTY_DLSS_DIR` + 21 `ProMods` | No | `[verified]` `launch.c:74-91,187-188` |
| Graphics | DLSS quality mode | `dlss` | Patch `DLSS: quality mode` (`DLSS_Q[]`) | No | `[verified]` `launch.c:79,86-87` |
| Graphics | Shadow quality | `shadowq` | Patch prefix `Shadows quarter` (8 mods) | No | `[verified]` `launch.c:106`, `patch_mod_names.txt:26-33` |
| Graphics | Crowd | `crowd` | Patch prefix `No crowd` (5 mods, inverted UI) | No | `[verified]` `launch.c:105`, `patch_mod_names.txt:7-11` |
| Graphics | Depth of field | `dof` | Patch `No depth of field` (inverted UI) | No | `[verified]` `launch.c:105`, `patch_mod_names.txt:4` |
| Graphics | Motion blur | `blur` | Patch `No motion blur` (inverted UI) | No | `[verified]` `launch.c:105`, `patch_mod_names.txt:21` |
| Graphics | Film grain | `film_grain` | Patch `No film grain` (migrates from `launch.film`) | No | `[verified]` `patch_mod_names.txt:22` |
| Graphics | Filmic pass | `film_filmic` | Patch `No film effects: filmic pass` (migrates from `launch.film`) | No | `[verified]` `patch_mod_names.txt:23` |
| Graphics | Vignette | `film_vignette` | Patch `No film effects: vignette` (migrates from `launch.film`) | No | `[verified]` `patch_mod_names.txt:24` |
| Graphics | Lens dirt | `film_dirt` | Patch `No film effects: lens dirt` (migrates from `launch.film`) | No | `[verified]` `patch_mod_names.txt:25` |
| Graphics | FXAA (post) | `fxaa` | `--fxaa true\|false` | **Yes** | `[verified]` `emulator_help.txt:74` |
| Graphics | Optimized shaders | `tuned` | Env `KYTY_SHADER_REPLACE=<shaderDir>` | No | `[verified]` `launch.c:203` |
| Audio | Master / Main / Music / Pad | `audio_master`, `audio_main`, `audio_music`, `audio_pad` | `--audio-master-volume`, `--audio-main-volume`, `--audio-music-volume`, `--audio-pad-speaker-volume` (0-200) | **Yes** | `[verified]` `emulator_help.txt:18-22` |
| Controls | DualSense features | `dualsense` | `--dualsense-fix` | No | `[verified]` `launch.c:217`, `emulator_help.txt:32-34` |
| Controls | Vibration intensity | `ctrl_vib` | `--controller-vibration <0-100>` | **Yes** | `[verified]` `emulator_help.txt:17` |
| Controls | Controller speaker vol | `ctrl_vol` | `--controller-volume <0-100>` | **Yes** | `[verified]` `emulator_help.txt:16` |
| Controls | Lightbar color | `ctrl_color` | `--controller-color #RRGGBB` | **Yes** | `[verified]` `emulator_help.txt:15` |
| Game | Console language | `lang` | `--console-language <0-29>` (default 18) | **Yes** | `[verified]` `emulator_help.txt:36`, `launch.c:216`; non-1/18 names `[guess]` |
| Game | Player name | `user_name` | `--user-name "<name>"` (1-16 UTF-8 bytes) | No | `[verified]` `emulator_help.txt:12`, `launch.c:217` |
| Game | Skip intro logos | `intro` | Patch prefix `Skip intro logos` (2 mods) | No | `[verified]` `launch.c:106`, `patch_mod_names.txt:34-35` |
| Game | Unlock fighters & skins | `unlock` | Patch prefix `Unlock all` (4 mods) | No | `[verified]` `launch.c:106`, `patch_mod_names.txt:12-15` |
| Game | Trophy notifications | `trophy` | `--trophy-notifications true\|false` | **Yes** | `[verified]` `emulator_help.txt:57`, `launch.c:218` |
| Advanced | Engine build | `engine` | `kyty_emulator.exe` vs `kyty_emulator-merge.exe` | No | `[verified]` `launch.c:174` |
| Advanced | Performance overlay | `overlay` | `--perf-overlay true\|false` | No | `[verified]` `launch.c:217`, `emulator_help.txt:58` |
| Advanced | Diagnostics log | `diag` | `--drain-stats 30` + `nvidia-smi` CSV job | No | `[verified]` `launch.c:220,229-241`, `emulator_help.txt:60` |
| Advanced | Async pipelines | `async_pipe` | `--async-pipelines true\|false` | **Yes** | `[verified]` `launch.c:218`, `emulator_help.txt:68` |
| Advanced | Shader precompile | `shader_pre` | `--shader-precompile true\|false` | **Yes** | `[verified]` `emulator_help.txt:42` |
| Advanced | Paths (4 folders) | `path_run`, `path_game`, `path_dlss`, `path_shaders` | `RUN_DIR`, `--game`, `KYTY_DLSS_DIR`, `KYTY_SHADER_REPLACE` | No | `[verified]` `launch.c:17-21,188,203` |

## Languages
English is in the source; `Tr()` (`lang.h`) gives the text in the chosen language, `lang/<code>.txt` has the translations, `lang/README.md` says how. The picker is the first row of the Display tab (`launch.ui_lang`; not saved = the language Windows is shown in) and works at once. In English the pages are drawn exactly as before; in another language rows, boxes and buttons grow with their texts (`Flex()`), and what cannot grow gets a smaller font, then "..." with the whole text under the mouse. Reports and logs are English always (`UiLangReport`). `--pages <folder> --lang <code>` makes a picture of every page without a window.

## 4. What Could Not Be Verified Here
- **MSVC compilation & linking (`build.cmd`)**: This environment is Linux without MSVC `cl`, Windows SDK headers, or `table.inc` (generated from `eboot.bin`). Patch-displacement and mod-filtering logic was unit-tested under `gcc`, but full compilation, `--selftest` against the real `portheon-patch.json`, `shots.ps1` visual capture, and `e2e.ps1` against `fakegame.c` must be run on Windows.
- **Runtime behavior on Windows 10/11**:
  - `sce_sys\pic1.png` / `pic0.png` / `icon0.png` hero art loading and aspect-fill crop against the real UFC 6 game folder.
  - DXGI adapter order vs. Kyty's Vulkan physical device index (`--gpu`) on multi-GPU systems (`[guess]` that single-GPU index 0 matches; `Auto` omits `--gpu`).
  - Newly exposed Experimental flags (`--hdr`, `--present-mode Fifo|Immediate`, `--fxaa`, `--audio-*`, `--controller-*`, `--trophy-notifications true`, `--async-pipelines false`, `--shader-precompile false`) in UFC 6.
  - Non-1 / non-18 `--console-language` IDs (`[guess]` based on standard PS4/PS5 `SceSystemParamLang` numbering).
