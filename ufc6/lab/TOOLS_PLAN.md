# Tools plan: faster, more accurate optimization passes (2026-12-06)

Each tool removes one slow or error-prone step seen in the work so far. Ranked by value per effort.

## 1. `fightreport.py`: one standard summary per fight, plus a diff of two fights (small, ~1 h)
- **Pain:** every fight is read by hand: ab-summary, grep of drain-stats/workload/chain lines, then compared with older logs by memory. Mistakes so far: misreading which run was Pro, the 1440 vs native1440 confusion.
- **Tool:** `fightreport.py <log> [<older log>]` prints:
  - the run's words, mode (base/Pro, render/output size) and engine build stamp;
  - fps, p50/p95/p99, >20 ms %, and ON/OFF with pair wins (reuses ab-summary's logic);
  - GPU busy, gap, tick-wait and full-drain per frame; draws, dispatches, uploads and write-faults per frame;
  - flush-skip stats; hitches; any Fatal Error, already symbolized.

  With a second log it prints the deltas side by side.
- **Also:** append one row per fight to `run\_Logs\runs.csv` (stamp, words, fps, p95, GPU ms, draws, notes), so trends and baselines are one look away.

## 2. Translator A/B over the whole shader journal, weighted by real cost (small to medium, ~2-3 h)
- **Pain:** a translator change is judged by a game fight and by a few hand-checked shaders.
- **Already there:** `--shader-bench --time` prints driver register counts (VK_KHR_pipeline_executable_properties), and the bench translates all ~1,200 recorded shaders offline in seconds.
- **Tool:** `transab.py <exe A> <exe B> [env switches]`:
  - runs both benches;
  - joins the results per shader on registers, instructions, spill/occupancy stats and SPIR-V hash;
  - weights each shader by its measured GPU ms per frame, taken from the latest Nsight table (`regimes.py` output);
  - prints "this change frees N registers on shaders worth X ms/frame" and flags every shader whose SPIR-V changed (the correctness review list).
- **Use:** the shaders-02 translator findings get scored before any game run.

## 3. Sampled GPU zones: per-pass GPU ms in every normal fight, without Nsight (medium, ~3-4 h)
- **Pain:** today's per-shader zones force a GPU drain at every shader change, so they cost a lot of fps and runs use `nozones`. That leaves Nsight as the only per-pass profiler: an admin window, one capture per run, the game exits, and the exports have NaN cells and capture-span rows.
- **Tool:** `KYTY_GPU_ZONES_SAMPLE=<n>`:
  - time 1 frame in every n (say 1 in 300, about every 5 s) with timestamps at label boundaries;
  - every other frame runs with no zones, so the fight's fps stays true;
  - log a per-label ms table every 30 s.
- **Result:** every fight shows where the frame goes and how that changes over the fight, including crowd vs no crowd and ground vs standing.
- **Nsight** stays for deep metrics (SM idle, registers, occupancy).

## 4. Dispatch/draw replay harness: correctness and speed per shader, offline (medium, ~1 day)
- **Pain:** `lab\study5` built a one-off harness (pcfbench) for 0df40019. Each new shader replacement or translator change needs its own.
- **Tool:** generalize it:
  - `_dispatch_dumps` (inputs a fight already saves for chosen shaders: buffers, images, push words) feeds a harness that runs translation A and translation B on the same inputs;
  - it compares every output bit (with a float tolerance option) and times both with GPU timestamps;
  - draws are harder (render targets, blend state); start with compute, which is where most of the heavy shaders are.
- **Result:** any shader rewrite or translator change gets a correctness check and a timing before any fight.

## 5. Visual check at the A/B flips (small once 3 exists, ~2 h)
- **Pain:** glitches are caught only if the owner happens to notice them. Some appear only at certain moments (ground and pound, a specific referee).
- **Tool:** at each A/B flip, save the presented frame just before and just after (downscaled PNG, a few per fight). A script lines up ON/OFF pairs from similar moments and flags large per-region differences for a human look.
  - This is not an exact diff, since the game keeps moving, but it catches flicker, black bars and missing effects that the owner might miss.

## 6. Frame capture and replay: the gold standard (large, several days; only if 1-5 aren't enough)
- **Tool:**
  - record N frames of the guest GPU command stream plus the memory it reads (start-of-capture snapshot plus writes);
  - replay them in the emulator with no game, no input and no audio;
  - measure any engine change on exactly the same frames, unattended, as often as needed, with pixel-exact image diffs.
- **Effect:** turns every A/B into a deterministic, owner-free benchmark.
- **Cost:** a big engine feature: memory snapshotting, CPU-written data, timing.

## 7. Small helpers
- **`symstack.py <log>`:** symbolizes a Fatal Error stack against the matching exe copy (picked by the build stamp). This was manual tonight.
- **`patchfind.py`:** eboot search for render-setting constants and fields (e.g. the crowd map size 2048, shadow resolutions), using the UFC6-Cheats `eb` module. Prints candidate sites with the bytes around them, for game-side levers.
- **Qwen jobs:** narrow, `/no_think` prompts such as "explain this shader", "summarize this log section", "write this script". Run them only between fights; `lms unload` before the owner plays.

## Suggested order
1, then 2 (both cheap; they make every later pass more accurate), then 3 (removes most Nsight runs), then 4 and 5. Build 6 only if run-to-run noise still blocks decisions.
