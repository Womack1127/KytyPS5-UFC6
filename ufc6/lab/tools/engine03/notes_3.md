# tools-03 Notes: Sampled GPU Zones & A/B Flip Screenshots

## 1. How Each Part Works & Where It Hooks In

### Part 1 — Sampled GPU Zones (`KYTY_GPU_ZONES_SAMPLE=<n>`, bonus `KYTY_GPU_ZONES_SAMPLE_BURST=<k>`)

**Goal:** Record bottom-of-pipe zone timestamps only during `k` consecutive frames every `n` frames so non-sampled frames run with zero zone timestamps and true FPS, while still producing per-shader `gpu-zone` lines scaled per sampled frame plus sampled-frame overhead vs. neighbouring frames.

**Hooks & Data Flow:**
- **`engine/drainStats.h` & `engine/drainStats.cpp`**
  - Added `DrainStats::FrameCount()` returning `g_frames.load(std::memory_order_relaxed)` (already incremented once per new presented game frame in `CountFrame(true)`).
  - Added `DrainStats::RecordSampledZoneFrame(samples, count, frame_gpu_ns, neighbour_gpu_ns)` which atomically merges one complete sampled frame's zone intervals into `g_zones` and increments `g_zone_sample_totals` (`sampled_frames`, `frame_gpu_ns`, `neighbour_gpu_ns`, `neighbour_frames`) under `g_zone_mutex`.
  - Updated `ZoneSummary(uint64_t frames)`:
    - When `sampled.sampled_frames == 0` (i.e. `KYTY_GPU_ZONES=1` without `KYTY_GPU_ZONES_SAMPLE`), the code path and output format are byte-for-byte identical to before.
    - In sampled mode, all per-frame averages divide by `sampled_frames` instead of total `frames`, the `gpu-zones` header includes `(samples=<S> frame-gpu=<X.XX>ms neighbours=<Z.ZZ>ms overhead=<+O.OO>ms/<+P.P>%)`, and each `gpu-zone` line keeps its exact existing format with ` samples=<S>` appended.

- **`engine/commandScheduler.h` & `engine/commandScheduler.cpp`**
  - In `EnableAsyncSubmit()`: parses `KYTY_GPU_ZONES_SAMPLE` (default `0`, disabled) and `KYTY_GPU_ZONES_SAMPLE_BURST` (default `1`, clamped to `<= period`) via static lambdas using `KYTY_GETENV`. Either `KYTY_GPU_ZONES=1` or `KYTY_GPU_ZONES_SAMPLE>0` installs `MarkZoneThunk`. Prints `GPU zones: sampled (1/<n> frames, burst=<k>)` on startup.
  - In `BeginCommand()`: when `m_async_submit && DrainStats::Enabled()`, captures `m_command_frame = DrainStats::FrameCount()` (only when `m_zone_sample_period != 0`). Calls `BeginZones()` only when `m_zone_sample_period == 0 || IsZoneSampledFrame(m_command_frame)`, where `IsZoneSampledFrame(f)` is `f >= period && (f % period) < burst`.
    - On non-sampled frames, `m_zone_chunk` stays `UINT32_MAX`: `MarkZoneThunk` returns immediately without recording any `vkCmdWriteTimestamp`, and `EndZones()` is a no-op.
  - **Query completion without waiting in normal frames:**
    - `WriteEndTimestamp()` and `EndZones()` already defer `ReadTimestamps(slot, frame)` and `ReadZones(chunk, marks, frame)` onto `m_pending_operations` keyed by `CurrentTick()`. `PopPendingOperations()` runs them on `Thread_Gpu` in strict tick order only after `m_master.IsFree(tick)` is true.
    - Because both callbacks carry the same `m_command_frame`, the exact same command buffers contribute to a sampled frame's `gpu-busy` (`ReadTimestamps`) and its `zones` (`ReadZones`).
  - **Per-frame retirement & overhead vs. neighbours (`RetireSampledFrames`):**
    - A small `std::deque<SampledFrameRecord> m_frame_samples` (accessed exclusively on `Thread_Gpu`, no mutex) accumulates `gpu_busy_ns` for every frame and buffers `ZoneSample`s for sampled frames.
    - Once `ReadTimestamps` advances past `burst_end + SampleNeighbourRadius` (`SampleNeighbourRadius = 2`), all CBs of the sampled frame(s) and their non-sampled neighbours (`[burst_start - 2, burst_start - 1]` and `[burst_end + 1, burst_end + 2]`) have completed.
    - Each completed sampled frame is committed atomically via `DrainStats::RecordSampledZoneFrame(...)` (so `ZoneSummary` never sees a split/half-recorded frame) and prints a single `gpu-zone-sample:` diagnostic line comparing `gpu-busy`, `zones` (with `ratio`), and `neighbours` (with signed ms and % overhead).

---

### Part 2 — Screenshots at A/B Flips (`KYTY_DEBUG_AB_SHOTS=<dir>`)

**Goal:** Automatically capture the presented swapchain image before (`-2` frames) and after (`+4` frames) each A/B flip, with zero cost when unset, and compare pairs offline with `abshots.py`.

**Hooks & Data Flow:**
- **`engine/debug.h` & `engine/debug.cpp`**
  - Added `AbShotsDir()`, `AbShotsEnabled()`, `AbConsumePendingFlip()`, `AbCommitPendingFlip()`, and `AbWindowIndex()`.
  - In `DrawPhaseTimer::End()` (end of each 5 s A/B window):
    - When `KYTY_DEBUG_AB_SHOTS` is unset, `g_ab_off` flips immediately as before.
    - When `KYTY_DEBUG_AB_SHOTS` is set (and timer-driven, i.e. `AbOffFile() == nullptr`), `DrawPhaseTimer::End()` sets `g_ab_flip_pending = true` instead of flipping immediately. This lets the presenter capture a clean `-2` pre-flip frame in the old A/B state, wait 2 frames, flip `g_ab_off` cleanly at a frame boundary via `AbCommitPendingFlip()`, and capture `+4` frames later in the new A/B state.
    - For file-driven A/B (`KYTY_DEBUG_AB_OFF_FILE`), `Presenter::Impl::Present()` detects the `AbFeatureOff()` transition directly, captures the frame at detection as `before`, and captures `+4` frames later as `after`.

- **`engine/swapchain.cpp`**
  - **Swapchain usage (`Swapchain::Create`):** When `AbShotsEnabled()` is true and `surface.capabilities.supportedUsageFlags` includes `vk::ImageUsageFlagBits::eTransferSrc`, adds `eTransferSrc` to `create_info.imageUsage` and sets `m_transfer_src = true`. Untouched when unset.
  - **Host-visible readback buffer (`EnsureShotBuffer` / `ReleaseShotBuffer`):** Lazily allocates one `eTransferDst` `vk::Buffer` backed by `eHostVisible | eHostCoherent` memory on the first captured frame (sized `width * height * 4`), reuses it across all flips, and frees it in `Swapchain::Destroy()`.
  - **Copy & wait (`Swapchain::RecordPresentCommands` & `Presenter::Impl::Present`):**
    - On capture frames only (`capture_shot == true`), transitions `m_images[m_image_index]` to `eTransferSrcOptimal` after the final blit/filter/overlay pass, records one `copyImageToBuffer` into `m_shot_buffer`, then transitions the swapchain image to `ePresentSrcKHR` with a `BufferMemoryBarrier` (`eTransferWrite -> eHostRead`).
    - After `swapchain.Present()` succeeds, waits once on `present_scheduler.Wait(shot_tick)` (only on capture frames) and calls `swapchain.SaveCapturedShot(shot_path)`.
  - **Zero-dependency PNG writer (`WriteRgbPng` + `ConvertSwapchainToRgb`):**
    - Converts `eB8G8R8A8Unorm`/`Srgb`, `eR8G8B8A8Unorm`/`Srgb`, `eA2B10G10R10UnormPack32`, and `eA2R10G10B10UnormPack32` to 24-bit RGB and writes a spec-compliant stored-zlib (`BTYPE=00`, RFC 1950 + RFC 1951) PNG with CRC-32 and Adler-32.
    - Filenames: `flip_<NNNN>_<before|after>_win<WWWW>_ab-<on|off>_f<FFFFFF>.png`.

- **`abshots.py`**
  - Python 3.9+ stdlib only (auto-uses `numpy` when installed for fast ~50 ms/pair processing at 1440p; falls back cleanly to pure stdlib or `--no-numpy`).
  - Decodes PNGs (supports 8-bit RGB/RGBA and all 5 PNG filters), computes per-flip `mean_abs_diff`, `pct_over_thresh` (default `threshold=16/255`), and `max_diff`, and writes compressed inferno-colormap heatmap PNGs.
  - Flags outliers relative to the **run's median and MAD** (`max(median * ratio_mult, median + mad_mult * 1.4826 * MAD)` with small static-scene floors), not against zero, so normal camera/fighter motion does not trigger false positives.

---

## 2. Verified in Files vs. Guessed

### Verified directly in the provided `engine/` files
- `commandScheduler.cpp` / `.h`: `BeginCommand`, `WriteStartTimestamp`, `WriteEndTimestamp`, `ReadTimestamps`, `BeginZones`, `MarkZoneThunk`, `MarkZone`, `EndZones`, `ReadZones`, `PopPendingOperations`, `EnableAsyncSubmit`, `ZoneChunkQueries = 4096`, `ZoneChunks = 64`, `m_pending_operations` FIFO tick-ordered completion.
- `drainStats.cpp` / `.h`: `g_frames` atomic counter, `CountFrame(bool new_frame)`, `RecordZones`, `ZoneSummary(uint64_t frames)`, exact `gpu-zone` and `gpu-zones` format strings (also cross-checked against `examples/zones_block_pro_fight.txt`).
- `debug.cpp` / `.h`: `AbEnabled()` requires `KYTY_DEBUG_AB` **and** either `KYTY_DEBUG_DRAW_PHASES` or `KYTY_DEBUG_AB_OFF_FILE`; 5 s window flip in `DrawPhaseTimer::End()` (line 1597); `KYTY_GETENV` and static lambda conventions.
- `swapchain.cpp`: `Swapchain::SelectFormat()` (`eB8G8R8A8Unorm`, `eR8G8B8A8Unorm`, HDR10 ST2084), `Swapchain::Create()` (`imageUsage` lacked `eTransferSrc`), `Swapchain::Destroy()`, `Swapchain::RecordPresentCommands()`, `Swapchain::Submit()`, `Swapchain::Present()` (uses `m_window.graphic_ctx.queue` under `queue_mutex`), `Presenter::Impl::Present(bool new_frame)` (calls `window.UpdateTitle(new_frame)`).
- Local verification in sandbox: `engine.patch` tested with `git apply --check` against the original files; `WriteRgbPng` extracted verbatim from `swapchain.cpp`, compiled with `g++ -std=c++20 -Wall -Wextra -O2`, and verified end-to-end with Pillow and `abshots.py` (both `numpy` and `--no-numpy` paths).

### Guessed / Not Present in the Provided Archive
1. **`graphics.physical_device` in `swapchain.cpp` (`Swapchain::EnsureShotBuffer`):** `graphicContext.h` was not included in the archive. All verified fields on `GraphicContext` use `snake_case` (`device`, `queue`, `queue_family`, `queue_mutex`, `async_queue`, `async_family`, `screen_width`, `screen_height`, `presented_frames`), and `GetPhysicalDeviceProperties()` exists, so `graphics.physical_device` (`vk::PhysicalDevice`) is the most likely member name. If `GraphicContext` names it differently (e.g. `physical_dev` or `GetPhysicalDevice()`), update that single line in `Swapchain::EnsureShotBuffer()`.
2. **`window.UpdateTitle(new_frame)` -> `DrainStats::CountFrame(new_frame)`:** `windowInternal.h` / `window.cpp` were not in the archive, but `drainStats.cpp` confirms `CountFrame(bool new_frame)` is called from the single present thread once per presented frame and drives the `frames=` / `presents=` counters in `drain-stats`.
3. **`engine/gpuzones_call_sites.txt`:** Referenced in `PROMPT.md`, not present in the zip archive. All `GpuZones::Mark` call sites route through `GpuZones::g_marker` -> `CommandScheduler::MarkZoneThunk`, which is gated by `self->m_zone_chunk != UINT32_MAX`, so no call-site edits are needed.
4. **HDR swapchain formats:** `IsHdrSwapchainFormat()` is defined outside `swapchain.cpp`; `ConvertSwapchainToRgb()` handles `eA2B10G10R10UnormPack32` and `eA2R10G10B10UnormPack32` (8-bit truncated PQ values, suitable for before/after diffing).

---

## 3. How to Test It

Apply the patch from the repository root containing `engine/`:
```bash
git apply engine.patch
```

### Combined Fight Run (Sampled Zones + A/B Flip Screenshots)
Remember that `--drain-stats` is required for `KYTY_GPU_ZONES`, and `KYTY_DEBUG_DRAW_PHASES=all` (or `KYTY_DEBUG_AB_OFF_FILE=<path>`) is required for `KYTY_DEBUG_AB` to flip:
```bash
KYTY_GPU_ZONES=1 \
KYTY_GPU_ZONES_SAMPLE=300 \
KYTY_DEBUG_DRAW_PHASES=all \
KYTY_DEBUG_AB=<feature> \
KYTY_DEBUG_AB_SHOTS=_ab_shots \
<emulator_binary> --drain-stats ...
```
(Optionally add `KYTY_GPU_ZONES_SAMPLE_BURST=3` to sample 3 consecutive frames every 300 frames.)

### What You Should See in stdout
1. **At startup:**
   ```text
   GPU zones: sampled (1/300 frames, burst=1)
   ```
2. **Once per sampled frame (~every 10 s at 30 fps):**
   ```text
   gpu-zone-sample: frame=300 gpu-busy=25.40ms zones=24.85ms (ratio=0.98x) neighbours=18.20ms (n=4) overhead=+7.20ms (+39.6%)
   ```
   - `ratio` should be close to `1.00x` (verifying that the sum of zones ≈ the sampled frame's GPU time).
   - `overhead` shows the exact bottom-of-pipe timestamp penalty on the sampled frame compared to its 4 immediate non-sampled neighbours (`298, 299, 301, 302`).
3. **In each `drain-stats:` block (30 s window ≈ 3 samples at 30 fps):**
   - Overall `frames=` / `gpu-busy` reflects true (unsampled) FPS because 299/300 frames have no zone timestamps.
   - The zone block reports per-sampled-frame averages and sample count:
     ```text
       gpu-zones      24.85ms/frame (samples=3 frame-gpu=25.40ms neighbours=18.20ms overhead=+7.20ms/+39.6%): game-dispatch-async=6.12ms/28 ...
       gpu-zone       game-dispatch-async key=ba78160c39d50f77  4.263ms/frame n/frame=16.2 avg=262.6us samples=3
       gpu-zone       game-draw      key=62cbcbdc72ceec7e  1.149ms/frame n/frame=3.0 avg=387.7us area=1.55Mpx 249.5us/Mpx samples=3
     ```
4. **Around every 5 s A/B flip:**
   ```text
   ab-shot: _ab_shots/flip_0001_before_win0000_ab-on_f000148.png (2560x1440)
   ab-shot: _ab_shots/flip_0001_after_win0001_ab-off_f000154.png (2560x1440)
   ```
5. **Offline analysis:**
   ```bash
   python3 abshots.py _ab_shots --threshold 16 --csv _ab_shots/report.csv
   ```
   Prints the per-flip table with `mean_abs`, `x_med`, `pct>16`, and `FLAG` status, and writes heatmap PNGs to `_ab_shots/heatmaps/`.

---

## 4. Known Limits
- **Frame boundary alignment (Part 1):** `DrainStats::FrameCount()` increments on the presentation thread (`CountFrame(true)`), while `BeginCommand()` reads it on `Thread_Gpu`. Because presentation can lag recording by 1–2 submits, a sampled frame's window is shifted by ~1–2 submits relative to the guest flip packet. It still spans one full frame interval, and because `ReadTimestamps` and `ReadZones` share the exact same `m_command_frame` per command buffer, `zones` vs. `gpu-busy` remains exact.
- **Query pool capacity under large bursts (Part 1):** `ZoneChunks` is `64` (~23 submits/frame in a typical fight). Single-frame sampling (`burst=1`) and `burst=2` fit without wrapping; `burst >= 3` may wrap the 64-chunk pool and hit the existing `m_master.Wait(last)` inside `BeginZones()` on sampled frames only (never on normal frames).
- **Short `drain-stats` intervals with large `KYTY_GPU_ZONES_SAMPLE` (Part 1):** If a `drain-stats` interval completes before any sampled frame retires (e.g. a 5 s window with `SAMPLE=300` at 30 fps), that interval prints no `gpu-zone` lines; the next interval prints them once the sampled frame retires.
- **Uncompressed PNG size (Part 2):** Stored-zlib 24-bit RGB PNGs are ~11.1 MB at 2560×1440 (~6.2 MB at 1920×1080) with zero CPU compression stall during capture. Over a 3-minute fight (~36 flips = 72 shots), that is ~800 MB of disk space.
- **File-driven A/B pre-flip timing (Part 2):** With `KYTY_DEBUG_AB_OFF_FILE`, the engine cannot predict when an external script will create/delete the file, so `before` is captured on the first presented frame after the file state changes (usually still rendered under the previous state) rather than strictly `-2` frames prior. Timer-driven A/B (`KYTY_DEBUG_DRAW_PHASES`) captures at exact `-2` and `+4` frames.
- **HDR10 tone-mapping (Part 2):** If HDR10 is active, `ConvertSwapchainToRgb()` writes the top 8 bits of each 10-bit PQ channel directly. Before/after diffs remain valid for detecting visual regressions, though the raw PNG looks washed out in an SDR viewer.
- **Scene cuts during a flip (Part 2):** A genuine camera cut or replay transition occurring between `-2` and `+4` frames will also spike `mean_abs_diff` and get flagged by `abshots.py`; inspecting the generated heatmap PNG distinguishes a full-frame camera cut from a localized shader/rendering artifact.
