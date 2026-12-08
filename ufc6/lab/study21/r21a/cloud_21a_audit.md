# cloud-21a Portability Audit & Implementation Guide (KytyPS5 / UFC 6 `PPSA23566`)

Every codebase claim below is tagged `[verified] (file:line)`; hardware/driver behavior from vendor documentation or unincluded files is tagged `[vendor docs]` or `[guess]`.

---

## 1. Device Matrix

### How this codebase resolves host subgroup size `[verified]`
- `vulkanWindow.cpp:722-730`:
  - `subgroup_size = properties11.subgroupSize`
  - `min_subgroup_size = subgroup_size_control.minSubgroupSize`
  - `max_subgroup_size = subgroup_size_control.maxSubgroupSize`
  - `required_subgroup_size_stages = subgroup_size_control.requiredSubgroupSizeStages`
  - `compute_subgroup_size_control_enabled = supported_features13.subgroupSizeControl && (required_subgroup_size_stages & eCompute) && minSubgroupSize <= 64 && maxSubgroupSize >= 64`
- `vulkanWindow.cpp:857-858`: `features13.subgroupSizeControl` is enabled **only** when `compute_subgroup_size_control_enabled` is true (or when AMD FSR is loaded, `vulkanWindow.cpp:869`).
- `graphicContext.h:149-151`: `SupportsComputeWave64() = (subgroup_size == 64u) || compute_subgroup_size_control_enabled`.
- `pipelineCache.cpp:2486, 2962`: `input_info.host_subgroup_size = SupportsComputeWave64() ? 64u : 32u`.
- **Crucial finding `[verified]`**: Neither `vulkanWindow.cpp` nor `pipelineCache.cpp` enables `subgroupSizeControl` for `maxSubgroupSize == 32` GPUs (Intel), and no compute pipeline pins `VkPipelineShaderStageRequiredSubgroupSizeCreateInfo` for 32-lane shaders in the included files `[guess]` (guest compute pipeline creation is in an unincluded file).

| GPU Family | Vulkan Subgroup Properties `[vendor docs]` | `compute_subgroup_size_control_enabled` `[verified]` | `SupportsComputeWave64()` / `host_subgroup_size` `[verified]` | Same SPIR-V as RTX 3090? (Exact-hash replacements) | What 32-lane-assumed replacements do here |
|---|---|---|---|---|---|
| **NVIDIA Turing / Ampere / Ada** (RTX 20/30/40, e.g. RTX 3090) | `default=32`, `min=32`, `max=32`, `subgroupSizeControl=true` | `false` (`max < 64`) | `false` / **32** | **Yes** (52/52 match when translation switches match) | Native 32-lane warps; identical to RTX 3090. |
| **AMD RDNA2 / RDNA3 (Windows Adrenalin)** (RX 6000/7000) | `default=32` or `64` (driver-dependent; Windows Adrenalin often reports `default=64`, `min=32`, `max=64`, `compute` in `requiredSubgroupSizeStages`) | `true` (`min<=64 && max>=64`) | `true` / **64** | **No** (0/52 exact-hash match; wave64 guest shaders skip 2-lane projection) | Without `requiredSubgroupSize=32`, AMD runs wave32 or wave64 by heuristic. Wave-agnostic replacements (`505c73f3`, `f390c8f7`) work cleanly at 32 or 64; wave32-assuming ones (`049c677f` `subgroupAny`, single-`uint` ballot, `gl_SubgroupSize==32`) misbehave if compiled as wave64. |
| **Intel Arc (Alchemist / Battlemage, Windows)** | `default=16` or `32` (often `16`), `min=8`, `max=32`, `subgroupSizeControl=true` | `false` (`max=32 < 64`) | `false` / **32** | **Yes** (translation bytes match RTX 3090, so all 52 exact hashes *would* load!) | **HIGH HAZARD**: `features13.subgroupSizeControl` is OFF (`vulkanWindow.cpp:857`), so Intel compiles compute shaders at **SIMD8 or SIMD16** based on register pressure! Any replacement assuming 32-lane warps (single-`uint` ballot, `gl_SubgroupSize==32`, `subgroupAny` across 32 lanes, or implicit 32-lane lockstep) silently corrupts output or hangs. Wave-agnostic shaders (`505c73f3`, `f390c8f7`) run safely at SIMD8/16/32. |
| **AMD RDNA2/RDNA3 iGPU** (Ryzen 6000/7000/8000 / Phoenix / Hawk Point) | `default=32` or `64`, `min=32`, `max=64`, `subgroupSizeControl=true` | `true` | `true` / **64** | **No** (0/52 exact-hash match) | Same as AMD dGPU. Also note unified memory (`DEVICE_LOCAL | HOST_VISIBLE` heap is large), so `STAGING_DEVICE` allocates 512 MiB of shared RAM. |
| **Intel Iris Xe / Arc iGPU** (Gen12 / Meteor Lake / Lunar Lake) | `default=16` or `32`, `min=8`, `max=32` | `false` | `false` / **32** | **Yes** (exact hashes would load!) | Same **HIGH HAZARD** as Intel Arc dGPU: compiler picks SIMD8/16 without `requiredSubgroupSize=32`. |

---

## 2. Replacement Portability

### Audit of `example/*.comp` `[verified]`
1. **`example/505c73f3aa713b00.comp`** (`local_size_x = 64`):
   - **Subgroup ops / shared memory**: None. **100% subgroup-size agnostic** (safe on 8, 16, 32, 64).
   - **Required features**: `SPV_KHR_float_controls` `SignedZeroInfNanPreserve 32` (line 16), `GL_EXT_buffer_reference` / BDA for `KYTY_GPU_DIRTY_TRACK` (`vsharp.w[8..9]` -> `TrackEntry` +144B, lines 27-44), `GL_EXT_scalar_block_layout` + `uniform_buffers[1]` at `binding = 56` (line 22, requires `KYTY_UNIFORM_BUFFERS=1` & `uniformBufferStandardLayout`).
2. **`example/f390c8f7f6df562c.comp`** (`local_size = 8x8x1 = 64`):
   - **Subgroup ops**: None. Uses 9,216 B `shared` memory (lines 43-46) with an explicit workgroup-uniform `barrier()` (line 277) that fixes the RDNA2 wave64 lockstep hazard. **100% subgroup-size agnostic**.
   - **Required features**: `SignedZeroInfNanPreserve 32` (line 21), `uniform_buffers[1]` at `binding = 56` (line 30).
3. **`example/049c677f85fc3962.comp`** (`local_size = 8x8x1 = 64`):
   - **Subgroup ops**: `subgroupAny(lane_active)` (line 765) and `subgroupAny(need_fallback)` (line 961).
   - **Hazard**: Line 961 executes the fallback cubemap IBL block for *all* lanes in the subgroup if any lane has `need_fallback`, scaling by `rem_alpha` (which is `0.0` for non-fallback lanes, but `0.0 * NaN/Inf = NaN` if `g_raw` is non-finite). Changing subgroup width from 32 to 64 or 16 changes which lanes execute that branch. Must declare `required_subgroup=32`.
   - **Other**: Aliases `binding = 49` as `sampler` and `samplerShadow` (lines 31-33, legal in Vulkan); uses `SignedZeroInfNanPreserve 32` (line 16) and `uniform_buffers[1]` at `binding = 56` (line 25).

### General checklist of 32-lane / NVIDIA assumptions in hand-written replacements
- **Single-`uint` subgroup ballot** (`subgroupBallot(p).x`): truncates lanes 32..63 on wave64, leaves upper 16/24 bits zero on Intel SIMD16/8.
- **`gl_SubgroupSize` / `gl_SubgroupInvocationID` arithmetic** (shifts/masks assuming 32, e.g. `>> 5`, `& 31`, `shared x[2]` for 2 warps/CTA): out-of-bounds `shared` writes on SIMD16 (4 subgroups/CTA) or SIMD8 (8 subgroups/CTA) — **instant GPU crash/TDR on Intel**.
- **Implicit 32-lane lockstep**: omitting `barrier()`/`memoryBarrierShared()` between writes and reads within a 32-lane chunk fails on Intel SIMD8/16 and requires `subgroupBarrier()` or `barrier()`.
- **Subgroup-wide control flow (`subgroupAny`/`subgroupAll`)** where side effects or NaN-sensitive math depend on the 32-lane partition (`049c677f85fc3962.comp:961`).
- **Feature assumptions**: `SignedZeroInfNanPreserve 32` (universal on Vulkan 1.2+ desktop GPUs, check `float_controls.shaderSignedZeroInfNanPreserveFloat32`), `shaderFloat16` / `shaderInt8` (not enabled unless FSR is loaded in `vulkanWindow.cpp:866-871` or explicitly requested!), `bufferDeviceAddress` (for `KYTY_GPU_DIRTY_TRACK`), `uniformBufferStandardLayout` (for `binding = 56, scalar`).

### Sidecar Manifest Format (`<stem>.meta`) `[implemented in portability.patch]`
Plain `key=value` file sitting next to `<stem>.spv` (no JSON/YAML dependency):
```ini
# Example for wave-agnostic replacement (505c73f3aa713b00, f390c8f7f6df562c)
min_subgroup=8
max_subgroup=64
required_subgroup=0
features=float_controls_f32,bda,uniform_std

# Example for wave32-specific replacement (049c677f85fc3962)
min_subgroup=32
max_subgroup=32
required_subgroup=32
features=float_controls_f32,uniform_std
```
- **Fallback when `.meta` is absent**: Allowed on NVIDIA (`vendorID == 0x10DE`, so RTX 3090 is 100% unchanged) and on any GPU with fixed 32-lane subgroups (`min == max == default == 32`). Skipped safely on variable-subgroup non-NVIDIA GPUs (AMD 32..64, Intel 8..32) unless `KYTY_PORTABILITY_FORCE=1`.

### Keying by Guest Hash + Interface Fingerprint (Serving Wave64 Hosts) `[implemented in portability.patch]`
**Yes** — `ShaderRecompiler.cpp:917-940` runs `IR::CollectShaderInfo` and `IR::AllocateBindings` *before* `Spirv::EmitProgram` and `ApplyShaderReplacement`. None of `ir.bindings` (`descriptors`, `push_data_start_dword`, `UsesPushData()`, `ShaderDataDwords()`, `memory_offset_dword`, `dispatch_thread_dword`, `track`, `TrackDword()`, `buffer_strides`, `user_data_registers`, `table`) or guest workgroup geometry (`threads_num[3]`, `wave_size`, `lds_size_dwords`, `lds_storage`, `dispatch_thread_dimensions`) depend on `host_subgroup_size` `[verified]`.

- **Lookup order in `ApplyShaderReplacement`**:
  1. Primary (unchanged): `<dir>/<guest_hash>_<spirv_xxh3>.spv` (exact SPIR-V bytes — hits on RTX 3090 first).
  2. Fallback: `<dir>/<guest_hash>_iface_<iface_xxh3>.spv` (64-bit XXH3 of the guest-invariant interface struct above).
  3. Validate `<stem>.meta` against `Portability::ReplacementCompatible(...)`; log hit (`exact`/`iface`), `skipped`, or `kept`.
- **Deployment workflow**: To share wave-agnostic replacements with AMD RDNA2/RDNA3 testers, copy/symlink each wave-agnostic `.spv` to `<guest_hash>_iface_<iface_xxh3>.spv` (using the `iface` hex printed in the log) and drop its `.meta` sidecar alongside it.

---

## 3. Sync Audit of Every Default-On Engine Switch

| # | Switch | Source `[verified]` | Verdict | Exact Hazard | Fix (same speed) or Gate |
|---|---|---|---|---|---|
| 1 | `READBACK_QUEUE` | `vulkanWindow.cpp:437-470`, `graphicContext.h:103-109`, `bufferCache.cpp:1275-1282` | **Spec-correct** | None: uses `VK_SHARING_MODE_CONCURRENT`, timeline semaphore wait on `master_semaphore`, host `Invalidate()`, and auto-disables if no second transfer family exists. | **All GPUs** (no gate needed). |
| 2 | `UNIFORM_BUFFERS` | `vulkanWindow.cpp:918-932` | **Spec-correct (capability-checked)** | Already checks `uniformBufferStandardLayout && maxUniformBufferRange >= 64 KiB && robustUniformBufferAccessSizeAlignment <= 16`. Minor edge: non-16B-aligned buffer tails can read up to 15B past end instead of 0. | **All GPUs** (existing capability check). |
| 3 | `UNMAP_SKIP_DRAIN` | `renderContext.cpp:156-219` | **Spec-correct** | Host-side lifetime optimization; skips drain only for uncached ranges (or CPU-only ranges with `UNMAP_DRAIN_NEEDED=1` whose Vk handles defer-delete 2 ticks later). | **All GPUs**. |
| 4 | `STAGING_DEVICE` | `bufferCache.cpp:645-668, 757-766` | **Spec-correct (ReBAR-dependent)** | Allocates 512 MiB `DEVICE_LOCAL | HOST_VISIBLE` ring. Without ReBAR (256 MiB BAR), exhausts BAR or falls back to system RAM (512 MiB wasted). | **Capability gate**: NVIDIA or `DEVICE_LOCAL | HOST_VISIBLE` heap >= 1 GiB. |
| 5 | `DEFER_DIRTY_READS` | `bufferCache.cpp:938-950` | **Spec-correct** | Host-side readback deferral; synchronizes when readback actually publishes. | **All GPUs**. |
| 6 | `GPU_DIRTY_TRACK` | `bufferCache.cpp:686-692`, `textureCache.cpp:327-337`, `descriptors.cpp:2875-2878` | **Spec-correct** | Uses Vulkan 1.2 BDA `atomicOr` to bitmap buffer; affects shader interface (`TrackDword()`). | **All GPUs** (requires BDA, already required). |
| 7 | `FILL_BATCH` | `bufferCache.cpp:2064-2136, 2138-2195` | **Spec-correct** | Batches non-overlapping `vkCmdFillBuffer` calls between one pre/post barrier; flushes on overlap. | **All GPUs** (keep `FILL_BATCH_NARROW` gated). |
| 8 | `UPLOAD_BATCH_NARROW` | `bufferCache.cpp:2076-2086, 2238-2355` | **Relies on NVIDIA behaviour** | Uses per-span `vk::BufferMemoryBarrier` with `kBufferStages` + `LaterAccessOr(BufferCache)` on post-barrier; omits `eHost` dst and relies on span completeness against BDA aliases. | **Gate: NVIDIA-only** (fix: keep `eIndirectCommandRead` when `LATER_ACCESS` is off, verify with SyncVal). |
| 9 | `FILL_BATCH_NARROW` | `bufferCache.cpp:2088-2098, 2146-2185` | **Relies on NVIDIA behaviour** | Same as `UPLOAD_BATCH_NARROW`: per-span `BufferMemoryBarrier` + `LaterAccessOr(Fill)`, omits `eHost` dst. | **Gate: NVIDIA-only** (verify with SyncVal). |
| 10 | `GLOBAL_BARRIER_LITE` | `shaderResourceBarrier.cpp:123-140`, `graphicsRun.cpp:2842-2862`, `context.cpp:272-280` | **Relies on NVIDIA behaviour** | Drops ~1,100 guest `EVENT_WRITE` full memory barriers/frame. Any BDA/aliased/untracked GPU-to-GPU dependency loses its cache flush; AMD RDNA L0/L1/GL2 requires explicit invalidation. | **Gate: NVIDIA-only** (until SyncVal proves 0 hazards). |
| 11 | `SHADER_BARRIER_NARROW` | `shaderResourceBarrier.cpp:64-106, 166-190` | **Relies on NVIDIA behaviour** | Drops `eConditionalRenderingEXT` / `eConditionalRenderingReadEXT` (used for GPU-written DCC clear keys, `graphicContext.h:44`) and `eHost` from `dstStageMask`/`srcStageMask`; wraps dst in `LaterAccessOr(Dispatch)`. | **Gate: NVIDIA-only**. Spec-correct fix at same speed: OR `eConditionalRenderingEXT` + `eConditionalRenderingReadEXT` when `conditional_rendering_enabled`, and disable `LATER_ACCESS`. |
| 12 | `COMPUTE_CHAIN` | `debug.cpp:664-674`, `renderCompute.cpp:2308, 2585, 2604`, `context.cpp:89-96` | **Relies on NVIDIA behaviour** | Defers `ShaderAccessBarrier` between consecutive compute dispatches. Overlapping BDA/buffer accesses without a guest flush race on AMD RDNA per-WGP L0/L1 caches. | **Gate: NVIDIA-only** (until SyncVal confirms zero compute-to-compute RAW/WAW). |
| 13 | `CHAIN_IMAGE_SKIP` | `image.cpp:452-468`, `renderCompute.cpp:2311, 2586` | **Relies on NVIDIA behaviour** | Skips `vkCmdPipelineBarrier2` on storage images inside a compute chain when `oldLayout == newLayout && !sample_after_write` -> **direct storage-image WAW/RAW hazard** on AMD/Intel L1 texture/storage caches. | **Gate: NVIDIA-only**. |
| 14 | `SAMPLE_GENERAL` | `descriptors.cpp:4110-4127` | **Spec-correct** | Keeps color image in `VK_IMAGE_LAYOUT_GENERAL` for sampling while **preserving** the `Image::Transit` write->read memory barrier. (Note: on AMD RDNA, `GENERAL` may inhibit DCC compression — minor perf trade-off, zero correctness hazard.) | **All GPUs**. |
| 15 | `INDIRECT_IN_CHAIN` | `renderCompute.cpp:1397-1407, 2618-2639` | **Relies on NVIDIA behaviour** | Omits `eAllCommands -> eDrawIndirect` barrier for chained indirect dispatches if `IndirectArgsVisible` sees no tracked write; unplaced BDA writes (`g_chain_unplaced_writes`) can escape detection -> stale/zero group counts or TDR. | **Gate: NVIDIA-only**. |
| 16 | `THREADCOUNT_MERGE` | `renderCompute.cpp:1412-1422, 2559-2567, 2604` | **Relies on NVIDIA behaviour** | Records thread-count conversion pass on `ChainHandle()`, skipping the compute-chain flush before it; directly coupled to `COMPUTE_CHAIN`. | **Gate: NVIDIA-only**. |
| 17 | `LATER_ACCESS` | `vulkanCommon.cpp:19-57`, `renderCompute.cpp:2615`, + 11 `LaterAccessOr` sites | **Relies on NVIDIA behaviour** | Strips `eIndirectCommandRead` (and defers access masks) from producer barriers across 12+ sites, assuming consumer barriers cover them. Direct Vulkan spec RAW violation on `vkCmdDispatchIndirect`/`vkCmdDrawIndirect` when combined with `INDIRECT_IN_CHAIN` or `thread_dimensions && later` (`renderCompute.cpp:2626`). | **Gate: NVIDIA-only**. |
| 18 | `GPU_WRITE_RANGES` | `textureCache.cpp:314-325, 2159-2166, 4561-4565` | **Spec-correct** | Partial 64 KiB block detile/upload for GPU buffer writes overlapping an image; keeps normal upload barriers and falls back to full upload if needed. | **All GPUs**. |
| 19 | `LABEL_JOIN_UPLOADS` | `graphicsRun.cpp:682-690` | **Spec-correct (correctness fix)** | Joins async upload helper threads before writing EOP labels so guest CPU doesn't overwrite pages mid-copy. | **All GPUs (must stay ON)**. |
| 20 | `INDIRECT_THREADS_GPU` | `graphicsRun.cpp:2490-2509`, `renderCompute.cpp:2550-2568` | **Spec-correct** | Converts thread-dimension indirect dispatches on GPU instead of synchronous CPU stall. With `THREADCOUNT_MERGE` & `LATER_ACCESS` gated off on non-NVIDIA, barriers before/after the conversion pass are full. | **All GPUs**. |
| 21 | `WRITE_DATA_BACKED` | `graphicsRun.cpp:817-847` | **Spec-correct** | Mirrors small `WRITE_DATA` packets (<= 64 dw) into backing + cached Vulkan buffer in command order instead of write-fault GPU drain. | **All GPUs**. |
| 22 | `WRITE_DATA_SPLIT` | `graphicsRun.cpp:852-875` | **Spec-correct** | Splits <= 1024-dw / cross-page `WRITE_DATA` into <= 256 B same-page chunks through the same backed path. | **All GPUs**. |
| 23 | `THREADCOUNT_CPU` | `graphicsRun.cpp:2496-2515` | **Spec-correct** | Reads non-GPU-modified (`!IsRegionGpuModified`) thread-count indirect args directly from guest backing on CPU. | **All GPUs**. |
| 24 | `SUBMIT_MIN_INTERVAL_US=1000` | `graphicsRun.cpp:1054-1059, 1256-1263` | **Spec-correct** | Coalesces command buffer submissions within 1 ms; flushes immediately on idle or batched interrupt. | **All GPUs**. |
| 25 | `VB_IB_CACHE` | `renderDraw.cpp:1439-1446, 1499-1536, 2642-2723` | **Spec-correct** | Host-side CPU cache of clean read-only VB/IB bindings keyed by `(RangeMapGeneration, BufferSetGeneration)` + redundant bind elision. | **All GPUs**. |
| 26 | `DYNAMIC_STATE_CHAIN` | `renderDraw.cpp:586-622` | **Spec-correct** | Host-side CPU elision of redundant dynamic state commands when context register hash + pipeline/depth state are unchanged. | **All GPUs**. |
| 27 | `UPSCALER_BARRIER_NARROW` | `renderPssr.cpp:84-201` | **Relies on NVIDIA behaviour** | Assumes upscaler uses strictly `eComputeShader | eTransfer` and never writes read inputs; post-barrier omits `eVertexShader`/`eMeshShaderEXT`/`eHost`. Risky with opaque AMD FSR 3/4 runtime (`KYTY_FSR_DIR`); full barrier runs only once/frame (<0.02 ms). | **Gate: NVIDIA-only**. |
| 28 | `TILER_BARRIER_NARROW` | `tiler.cpp:52-66, 550-567, 738-750, 960-974, 1117-1131` | **Mostly spec-correct / minor hazard** | Drops `eHostWrite` & `m_stream_buffer` uniform barrier (spec-legal per Vulkan 7.9 *if* `m_stream_buffer` is `HOST_COHERENT` and written before submit), but post-barriers use `LaterAccessOr(Tiler)` (lines 606, 616, 1037, 1048). | **Gate: NVIDIA-only** (spec-correct fix: gate on `m_stream_buffer.IsCoherent() && !LaterAccessEnabled()`). |
| 29 | `CHAIN_DEPS` | `context.cpp:115-172`, `renderCompute.cpp:1523-1636`, `graphicsRun.cpp:2855-2858` | **Relies on NVIDIA behaviour** | Defers guest CS partial flushes (`0x07`) inside a compute chain using tracked range overlap; coupled to `COMPUTE_CHAIN` & `GLOBAL_BARRIER_LITE`. | **Gate: NVIDIA-only**. |

### Additional Title-Profile & Upscaling Notes `[verified]`
- **Core pinning (`main_title_profile_excerpt.cpp:85-86`)**: `KYTY_GPU_CORE=1`, `KYTY_SPEC_CORE=2` assume >= 4 physical cores on a single CCD. On 2-core CPUs or hybrid Intel P+E layouts, pinning can contend with OS/E-cores (recommend guarding in `main.cpp` on `hardware_concurrency() >= 6`).
- **Upscaling (`renderPssr.cpp:561-793`, `vulkanWindow.cpp:859-904`)**: On non-NVIDIA GPUs, set `KYTY_FSR_DIR` and unset `KYTY_DLSS_DIR` (`renderPssr.cpp:562` notes `fsr.cpp` stays off when `KYTY_DLSS_DIR` is set). Note `vulkanWindow.cpp:866-874` automatically enables FP16/INT8/dot-product/subgroupSizeControl when `Fsr::Loaded()` is true.

---

## 4. Capability Gate Patch (`portability.patch`)

- Adds `src/graphics/host_gpu/portability.h` and `src/graphics/host_gpu/portability.cpp` (remember to add `portability.cpp` to `CMakeLists.txt`!).
- Initialized once in `VulkanCreateDevice` (`vulkanWindow.cpp:936`) right after all Vulkan 1.2/1.3 properties and features are queried.
- Emits **one** `portability:` log line at startup:
  ```text
  portability: vendor=NVIDIA(0x10de) device="NVIDIA GeForce RTX 3090" driver="NVIDIA 566.36" (0x8df90000) cpu_cores=16 subgroup=32(min=32,max=32,ctrl=0,wave64=0) rebar=1 force=0 gated=[none] replacements=ufc6_spv(52/52)
  ```
- **RTX 3090 invariance**: `vendorID == 0x10DE` -> `gated=[none]`, `SupportsComputeWave64() == false`, exact-bytes replacement lookup runs first and accepts legacy `.spv` files without `.meta` -> **zero behavioral change on RTX 3090**.
- **`KYTY_PORTABILITY_FORCE=1`**: Overrides every switch gate and replacement compatibility check to `true` and logs `force=1` so AMD/Intel testers can benchmark the full set.

---

## 5. Tester Report Script (`tester_report.py`)

Stdlib-only Python 3 script. Run:
```bash
python3 tester_report.py kyty_ufc6.log
```
Scrubs all Windows (`C:\Users\...`, drive paths, UNC paths) and POSIX (`/Users/...`, `/home/...`) paths before output and prints a single Discord code block containing GPU/driver/CPU threads, `portability:` decisions, replacement hits/misses/skip reasons, 30-second FPS windows (from `workload`/`drain-stats` lines), and deduplicated crash/device-lost lines.

---

## 6. Sync-Validation Run Plan for RTX 3090

Kyty already has built-in validation support in `vulkanWindow.cpp:1113-1175, 1277-1303, 1385-1415` `[verified]`:
- `--vulkan-validation` enables `VK_LAYER_KHRONOS_validation` (`vulkanWindow.cpp:1113, 1145`).
- `KYTY_DEBUG_VK_ERRORS_NONFATAL=1` prevents validation errors from calling `EXIT` (`vulkanWindow.cpp:1278-1285`).
- `KYTY_DEBUG_VK_STDOUT=1` mirrors warnings/errors to stdout — first 3,000 messages, then every 100th (`vulkanWindow.cpp:1292-1302`).

### Step 1: Create `vk_layer_settings.txt` next to `kyty_emulator.exe` (or set `VK_LAYER_SETTINGS_PATH`)
```ini
# Enable Synchronization Validation (and turn off expensive GPU-AV/BestPractices)
khronos_validation.validate_sync = true
khronos_validation.syncval_submit_time_validation = true
khronos_validation.syncval_shader_accesses_heuristic = true
khronos_validation.syncval_message_extra_properties = true
khronos_validation.validate_core = true
khronos_validation.validate_best_practices = false
khronos_validation.validate_gpu_based = GPU_BASED_NONE

# Prevent log explosion: cap identical VUIDs to 10 occurrences
khronos_validation.duplicate_message_limit = 10

# Filter known-benign messages (swapchain / loader / optional ext noise)
khronos_validation.message_id_filter = UNASSIGNED-DEBUG-PRINTF,VUID-VkSwapchainCreateInfoKHR-imageExtent-01274,VUID-vkCmdSetViewport-viewportCount-01225
khronos_validation.report_flags = error,warn
```
*(Alternative via env vars without a file: `VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true`, `VK_KHRONOS_VALIDATION_SYNCVAL_SUBMIT_TIME_VALIDATION=true`, `VK_KHRONOS_VALIDATION_SYNCVAL_SHADER_ACCESSES_HEURISTIC=true`, `VK_KHRONOS_VALIDATION_DUPLICATE_MESSAGE_LIMIT=10`.)*

### Step 2: Run one 2-minute RTX 3090 session (main menu -> 1 fight round)
```bat
set VK_LAYER_SETTINGS_PATH=%CD%\vk_layer_settings.txt
set KYTY_DEBUG_VK_ERRORS_NONFATAL=1
set KYTY_DEBUG_VK_STDOUT=1
set KYTY_PORTABILITY_FORCE=1
kyty_emulator.exe --vulkan-validation <your normal UFC 6 args> > syncval_rtx3090.log 2>&1
```
Expect ~3–8× CPU overhead on the render thread (5–15 fps is normal with SyncVal); 2 minutes covering menu load + 30 s of fighting is enough to trigger every barrier pattern.

### Step 3: Triage the output to find barriers NVIDIA hides
1. **Group by VUID & hazard type**:
   ```bash
   grep -E "SYNC-HAZARD-" syncval_rtx3090.log | sed -E 's/.*(SYNC-HAZARD-[A-Z0-9_-]+).*/\1/' | sort | uniq -c | sort -rn
   ```
2. **Focus on the 4 real bug classes**:
   - `SYNC-HAZARD-READ-AFTER-WRITE` on `VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT` -> confirms `LATER_ACCESS` / `INDIRECT_IN_CHAIN` bug (`renderCompute.cpp:2626`).
   - `SYNC-HAZARD-WRITE-AFTER-WRITE` or `READ-AFTER-WRITE` on `vkCmdDispatch` / `vkCmdDispatchIndirect` storage buffers or storage images -> confirms `COMPUTE_CHAIN` / `CHAIN_IMAGE_SKIP` / `GLOBAL_BARRIER_LITE` / `CHAIN_DEPS` missing barrier.
   - `SYNC-HAZARD-READ-AFTER-WRITE` on `VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT` -> confirms `SHADER_BARRIER_NARROW` dropping conditional rendering stage (`shaderResourceBarrier.cpp:170`).
   - `SYNC-HAZARD-WRITE-AFTER-READ` on `vkCmdCopyBuffer` / `vkCmdFillBuffer` -> confirms `UPLOAD_BATCH_NARROW` / `FILL_BATCH_NARROW` missing prior-read stage.
3. **A/B confirm each switch**: Re-run with one NVIDIA-only switch disabled (or with `KYTY_PORTABILITY_FORCE=0` and a single switch re-enabled) until `SYNC-HAZARD-*` drops to zero. Every switch that produces **0** `SYNC-HAZARD-*` errors across a full fight can safely be promoted from `Policy::NvidiaOnly` to `Policy::All` in `portability.cpp:kSpecs`!
