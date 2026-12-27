# `fightreport.py` Notes

## 1. Log Lines Relied On (Regex + Real Example)

Every line in the log is treated strictly as data (UTF-8 with `errors="replace"`). Setup values extracted from the log always override filename tokens when they disagree, and any disagreement is reported explicitly.

### Run Setup & Debug Flags

| Field | Regex | Real Example from Logs |
| --- | --- | --- |
| PS5 Pro mode | `^Title profile \S+:\s+PS5 Pro switches\b` (also `\bKYTY_TRINITY_MODE\s*=\s*([01])\b`) | `Title profile PPSA23566: PS5 Pro switches` |
| DLSS enabled | `^DLSS:\s+on,\s+model folder\s+(.+)$` | `DLSS: on, model folder C:\Users\USER\Desktop\PORTHEON-5.1.1\games\UFC6\novo\dlss` |
| PSSR2 render → output | `^PSSR2:\s+colour slot \d+\s+(\d+x\d+)\s*->\s*output slot \d+\s+(\d+x\d+)` | `PSSR2: colour slot 1 1708x960 -> output slot 0 2560x1440` |
| DLSS render / output fallback | `^DLSS request:\s+render\s+(\d+x\d+)\b` / `^DLSS resource output:\s+(\d+x\d+)\b` | `DLSS request: render 2560x1440 at 0,0 ...` |
| Applied cheats / patches | `^Successfully applied cheat:\s+(.+)$` | `Successfully applied cheat: Output 2560x1440 (native 1440p)` |
| Shader replacements | `^shader-replace:\s+([0-9a-fA-F]+)\s+translation\s+([0-9a-fA-F]+)\s*->\s*(.+)$` | `shader-replace: 0df40019f205c72d translation 40884c351ae83f22 -> C:\Users\USER\kyty-ufc6\run\..\lab\study5\replace\0df40019f205c72d_40884c351ae83f22.spv` |
| GPU zones active | `^\s+gpu-zones\s+([\d.]+)ms/frame:` and `^gpu-zones:` | `  gpu-zones      24.16ms/frame: unmarked=0.08ms/23 game-draw=6.41ms/1081 ...` |
| BDA capture (dirty run) | `^bda-capture:` | `bda-capture: cs ba78160c39d50f77 #0 td=1 args=404x1x1 groups=7x1x1 sdata=5 pages=60 (0.94 MiB)` |
| Other debug dumps | `^(?:dispatch-dump\|push-dump\|image-churn\|image-refresh\|queue-sync\|chain-breakers):` | *(matches per-switch debug streams enabled by `Play-perf.cmd`)* |

### Performance Windows (`drain-stats:` blocks)

| Field | Regex | Real Example from Logs |
| --- | --- | --- |
| 30 s window header | `^drain-stats:\s+([\d.]+)s\s+frames=(\d+)\s+\(([\d.]+)/s\)\s+presents=(\d+)\s*\|...` | `drain-stats: 30.0s frames=1207 (40.2/s) presents=1207 \| full-drain n=593 3477.9ms (2.88ms/frame) \| ... \| gpu-busy n=22987 27914.9ms (23.13ms/frame) \| gpu-gap n=22987 2083.4ms (1.73ms/frame) \| readback n=12130 282.2MiB clean=92` |
| Frame-time percentiles | `^\s+frame-times\s+p50=([\d.]+)ms\s+p95=([\d.]+)ms\s+p99=([\d.]+)ms\s+max=([\d.]+)ms...` | `  frame-times    p50=23ms p95=33ms p99=38ms max=61ms >=25ms=305 of 1207 (25.3%)` |
| Workload summary | `^\s+workload\s+at=(\S+)\s+draws/f=(\d+)\s+dispatches/f=(\d+)\s+submits/f=([\d.]+).*?\bpipelines=(\d+)\s+\(([\d.]+)ms\)\s+shaders=(\d+)` | `  workload       at=00:25:52 draws/f=3793 dispatches/f=911 submits/f=20.0 ... pipelines=30 (7ms) shaders=0 ...` |
| Fight shader compiles | `^\s+shader-compile\s+\S+\s+\S+\s+n=(\d+)\s+([\d.]+)ms` | `  shader-compile unattributed               DISPATCH_DIRECT            n=4         68.31ms avg=17.078ms` |

### A/B Testing & Engine Stats

| Field | Regex | Real Example from Logs |
| --- | --- | --- |
| A/B toggle | `^debug-ab:\s+(on\|off)\s+at\s+([\d.]+)\s*s\b` | `debug-ab: on at 179138.544 s` |
| A/B per-frame timestamp | `^ab frame\s+(\d+)\s+([01])$` | `ab frame 179309452340700 0` |
| Compute chain | `^compute chain:\s+(\d+)\s+of\s+(\d+)\s+dispatches without barriers before them\s+\(([\d.]+)%\),\s+(\d+)\s+ended a rendering instance` | `compute chain: 3953256 of 5300000 dispatches without barriers before them (74.6%), 5407 ended a rendering instance` |
| Chain-deps (5 s) | `^chain-deps\s+\d+\s*s:\s+([^\|]+)` | `chain-deps 5 s: gds=1352 placed=165662 \| gds:228d33f886135987=432 ...` |
| Chain-flush (5 s) | `^chain-flush\s+\d+\s*s:\s+(.+)$` | `chain-flush 5 s: deferred=30814 no-chain=0 off=458 not-fenced=0 unplaced=1938 ranges=0` |
| Defer-reads (10 s) | `^defer-reads\s+\d+\s*s:\s+checks=(\d+)\s+deferred=(\d+)\s+flushes=(\d+)\s+unsupported=(\d+)\s+gave-up=(\d+)\s+off=(\d+)\s+fallback=(\d+)\s+([\d.]+)\s*ms,\s*interrupts while deferred=(\d+),\s*sites=(\d+)` | `defer-reads 10 s: checks=38634 deferred=2077 flushes=2275 unsupported=0 gave-up=0 off=0 fallback=2066 3376.3 ms, interrupts while deferred=0, sites=57 (learned 57, expired 0)` |
| Hitches | `^hitch:\s+frame\s+(\d+)\s+took\s+([\d.]+)\s*ms:\s*(.+)$` | `hitch: frame 8341 took 53 ms: full-drain n=2 21.9ms tick-wait n=1 0.2ms readback n=10 0.9MiB ... gpu-busy n=34 21.3ms gpu-gap n=34 32.4ms ...` |
| Hitches, newer logs | the same line; parts by `hitch_causes()` | `hitch: frame 8341 took 61 ms: draws=4100 shader 31.9ms n=2 other 24.1ms card-busy 14.0ms mostly: building a shader` (`hitch-detail:` behind it has the old counts) |

### Crash & Stack

| Field | Regex | Real Example from Logs |
| --- | --- | --- |
| Device fault | `^(device-fault\S*:.*)$` | `device-fault-gds: [0x0]=0xb0 [0x4]=0x13f [0x8]=0x3` |
| Build header | `^---\s*Build\s*---$` | `--- Build ---` / `Source build 85789e3-dirty` |
| Fatal error header | `^---\s*Fatal Error\s*---$` | `--- Fatal Error ---` / `Not implemented (result != vk::Result::eSuccess) in C:\Users\USER/kyty-ufc6/src/src/graphics/host_gpu/renderer/masterSemaphore.cpp:381` |
| Raw stack | `^stack:\s+(.+)$` | `stack: 0x140f97d32 0x140922a05 0x1408c2e78 ...` |

---

## 2. Fight-Window Classification Rule

Each 30 s `drain-stats:` window is classified in order:

1. **Menu** if any of:
   - `fps >= 70.0`, OR
   - `gpu-busy < 10.0 ms/frame`, OR
   - `draws/f < 500` (when `workload` is present).
2. **Transition / loading** (partly menu, walkout, or heavy initial shader/pipeline compile) if any of:
   - `pipelines >= 200` (when `workload` is present), OR
   - `draws/f < 1800` (when `workload` is present — active UFC 6 fights draw ~2000–4800 draws/f), OR
   - it is the first non-menu window (with at least 2 non-menu windows present) and its `gpu-busy` is `< 85%` of the median `gpu-busy` of the remaining non-menu windows (ensures clean fallback if `workload` lines are absent).
3. **Fight**: all remaining windows.

### Comparison Against Self-Check Notes in `PROMPT.md`

- **`20261206_002422` (A/B `flushdeps`)**:
  - Our fight-window rule selects W3–W6 (starting at line 5733, after W1 menu and W2 transition). Restricting `ab frame` segments to complete segments (`>= 5 s`, `< 70 fps`) overlapping the fight yields **14 segments → 7 non-overlapping ON/OFF pairs**: ON **42.21 fps** vs OFF **40.30 fps**, p50 **22.9 vs 23.0 ms**, p95 **31.1 vs 33.9 ms**, **ON won 6/7 pairs**, median **+1.64 fps**, mean **+1.92 fps**.
  - Why this differs slightly from the hand-read self-check (`45.8 vs 41.2 fps`, `8 of 9 pairs`, median `+1.7`, mean `+4.3 fps`): the hand-read 9-pair calculation includes the 2 earlier transition/menu-boundary pairs (segments 2–5, where ON ran 65.6 and 57.6 fps during menu/loading while OFF ran 43.7 and 31.1 fps), which raises ON mean fps and mean delta (`+4.3 fps`). Our stricter fight-only windowing excludes those menu/loading segments, giving a cleaner steady-fight delta (`+1.64` median / `+1.92` mean) while confirming the same direction and nearly identical median (`+1.64` vs `+1.7`).
- **`20261206_040241` (`pro`, `native1440`, `dlaa`, `nozones`)**:
  - Our rule selects W3–W7 (30.5–39.6 fps, gpu-busy 23.86–26.72 ms/f). The self-check noted 34–40 fps and 23.9–25.6 ms/f, which corresponds to W4–W7. W3 (`draws/f=4186`, `pipelines=98`, `gpu-busy=26.72 ms/f`) is already full fight geometry with residual shader compiles (`612 ms`), so it passes the fight threshold rather than being dropped as transition.
- **`20261206_045857` (`pro`, `native1440`, `dlaa`, zones ON)**:
  - Selects W4–W18 (15 windows, **31.5–36.3 fps**, gpu-busy 23.82–26.35 ms/f), matching the self-check (`~31.5-36 fps`), flags `267 bda-capture:` lines as not clean, and reports both `masterSemaphore.cpp:381` fatal error stacks.
- **`20261206_045346` (`basedlss`, `quality`, zones ON)**:
  - Correctly identifies `mode=base`, `render 1708x960 -> output 2560x1440`, `upscaler=base DLSS (quality)`, `GPU zones=ON`, 1 fight window (W3, 33.0 fps), and crash at `masterSemaphore.cpp:381`.
- **`20261206_020901` (base, `1440`, crowd, `nozones`)**:
  - Correctly identifies `mode=base`, `render 2560x1440 -> output 1920x1080`, no upscaler, no A/B, clean run, fight windows W3–W7 (40.7–48.7 fps).

---

## 3. Known Limits

1. **Per-segment `gpu-busy` in A/B runs**: The emulator logs `gpu-busy` only in 30 s `drain-stats:` summaries, not per 10 s `debug-ab:` toggle or per `ab frame` line. Therefore, the A/B table reports per-segment FPS, p50, and p95 from `ab frame` nanosecond timestamps, while `gpu-busy` remains in the 30 s performance section.
2. **Base-mode render resolution without PSSR2/DLSS**: When neither PSSR2/DLSS nor `Output 2560x1440` cheats are present, the emulator does not print an explicit `render -> output` banner (`Presentation: frame shown at 2560x1440` reflects the host window, not guest video out). In those runs, `1440` / `900` / `plus` resolution is inferred from the `Play-perf.cmd` filename token.
3. **Unfocused windows**: Some late windows show `unfocused=30.0s` (e.g., W6–W7 in `020901`, W12–W13 in `045857`). Currently they remain classified as fight windows if their draw/GPU load stays at fight levels; adding an optional `--exclude-unfocused` filter would be a straightforward extension.
4. **Symbolizer external DLL frames**: Return addresses outside the emulator image (`0x7ff8...`, Windows system DLLs like `ucrtbase.dll` / `kernel32.dll` / `ntdll.dll`) cannot be resolved by `llvm-symbolizer --obj=<emulator.exe>` and are labeled `?? (external module)`.
5. **Multiple fatal error blocks**: When two threads hit a fatal error simultaneously (as in `045857`), all `--- Fatal Error ---` blocks are captured and symbolized in a single batched `llvm-symbolizer` invocation.
