# Implementation Notes

## 1. Bench Format & Parsing (`benchdiff.py`)

### Observed File Structure
From `bench/bench_cs_time_base_partial.txt` (1,128 lines, Windows CRLF line endings, 561 `rec` rows out of 762 selected records in a 1,212-record journal):

- **Header lines (lines 1–6):** journal key, version (`01.006.000`), uniform buffer limits, device capabilities (`NVIDIA GeForce RTX 3090, max LDS 49152, hw bounds on, bindless on, native fp16 on`), selected count, and the column header row.
- **`driver-stats` line (immediately precedes each `rec` row):**
  ```text
  driver-stats Register Count=35 Binary Size=4096 Stack Size=0 Local Memory Size=68719476736 Shared Memory Size=3584
  ```
- **`rec` row:**
  14 whitespace-delimited columns (`rec`, `hash`, `st`, `wv`, `lds`, `transl_ms`, `emit_ms`, `insts`, `blocks`, `bitcast`, `phi`, `select`, `spirv_xxh3`, `driver_s`) followed by a key-value `info` tail (`lds=`, `host_sg=`, `threads=XxYxZ`, `bufs=`, `imgs=`, `push=`, `ir_blocks=`, `ir_phis=`, `ir_selects=`, `sdata=`, `strides=`, `formats=`, binding descriptors).
- **Duplicate shader hashes:** 455 unique 64-bit hashes across 561 records (70 hashes have multiple records—for example `34bb9338542c4c7a` at rec 4 and rec 5 with different `spirv_xxh3` hashes, likely different specialization/pipeline states). `benchdiff.py` matches single-record hashes by `(hash, None)` and multi-record hashes by `(hash, rec_num)`.
- **NVIDIA `Local Memory Size` high-word quirk:** Every `driver-stats` line reports `Local Memory Size` starting at `68719476736` (`0x1000000000` = `2^36` = 64 GiB), with spilling shaders adding small multiples of 16 bytes (e.g., `68719476752 = 2^36 + 16`, `68719477024 = 2^36 + 288`). `benchdiff.py` masks out `0x1000000000` when that exact high-word bit is set so reported `spill/lmem` reflects the actual per-thread spill bytes (`0`, `16`, `32`, `288`, etc.).
- **Resilience:** Line endings are normalized via `.splitlines()`. Missing `driver-stats` lines leave driver fields as `None` (`?`/`n/a` in output) instead of crashing; error/crash lines emit parser warnings and clear any pending `driver-stats` so stats never attach to the wrong record.

### Cost Joining (`zones` and `nsight`)
- **Zones (`--cost`):** Parses `gpu-zone (game-draw|game-dispatch|game-dispatch-async) key=<16-hex> <ms>ms/frame`. Because `zones_block_pro_fight.txt` contains multiple 30-second `drain-stats` windows (plus a partial leading block), `ms/frame` is averaged across all appearances of each 16-hex shader hash. Non-shader zones (`buffer-copy`, `mesh-args`) are ignored.
- **Nsight (`--cost-nsight`):** Parses only the `== top labels by GPU time` section of `regimes_*.txt` (avoiding double-counting labels repeated in `== top labels by SM-idle time`), matches `dispatch <8-hex>` / `draw <8-hex>` by the 8-hex prefix of the 16-hex bench hash, and drops rows `> 8.0 ms` (whole-capture spans, consistent with `kinds.py` and `drawdiff.py`). Nsight times are kept separate from zone `ms/frame` because `regimes.py` sums GPU time across all traced frames in the capture rather than per frame.

---

## 2. GA102 (RTX 3090) Occupancy Model & Limits

### Model Parameters (Compute Capability 8.6)
- **Register file:** 65,536 32-bit registers per SM, partitioned across 4 SMSPs (16,384 registers per sub-partition).
- **Register allocation granularity:** 256 registers per warp (8 registers per thread, rounded up via `ceil(min(regs, 255) / 8) * 8`).
- **Warp & CTA limits:** Max 48 warps/SM (12 warps/sub-partition), 32 threads/warp, max 16 CTAs (workgroups)/SM.
- **Shared memory:** 64 KiB (65,536 B) per SM default for Vulkan compute, 128 B allocation granularity. Uses driver `Shared Memory Size` (which includes compiler-allocated shared memory, e.g., rec 14 has `lds=2048` in `info` but `Shared Memory Size=8704` in `driver-stats`).
- **Active occupancy:**
  `active_ctas = min(ctas_from_regs, ctas_from_warps, ctas_from_blocks, ctas_from_smem)`
  `occupancy = (active_ctas * warps_per_cta) / 48`
- **Estimated saving:** Applied **only** when `occ_before != occ_after` and registers are an active limiter (`reg_bound` before or after):
  `est_saving_ms = cost_ms * (1 - occ_before / occ_after)`

### Model Limitations
1. **Linear `1/occupancy` upper bound:** Assumes execution time scales inversely with active warps. Shaders bound by ALU throughput, DRAM/L1 bandwidth, atomic contention, or front-end `wait-for-idle` barriers (visible in Nsight `SM`, `L1`, `dram`, `wfi` columns) will realize only a fraction of the estimated gain.
2. **Occupancy saturation:** Above ~50% occupancy (24+ warps/SM), additional warps often yield diminishing latency-hiding returns on GA102.
3. **Register spills not priced into the occupancy formula:** Dropping from 255 regs (with heavy local memory spill) to 128 regs (zero spill) can yield *larger* real speedups than `1/occupancy` predicts because eliminated local-memory traffic also reduces L1/DRAM stalls. Raw spill deltas are printed alongside the model for this reason.
4. **SM shared-memory carveout:** GA102 supports up to 100 KiB shared memory/SM with dynamic L1/shared carveout; if the Vulkan driver opts into 96–100 KiB for high-LDS shaders (like `11699e14b6c65766` at 46,080 B), `ctas_from_smem` could be 2 instead of 1.
5. **Dispatch wave count / tail effects:** Small dispatches that do not fill all 82 SMs of the RTX 3090 are unaffected by per-SM occupancy.

---

## 3. Wave64 Projection Reading (from `.spvasm`)

In both `2ef93a49_translation_pro_b4d038fa.spvasm` (`LocalSize 128 1 1` vs. replacement `256 1 1`) and `ba78160c_translation_pro_36383440.spvasm` (`LocalSize 32 1 1` vs. replacement `64 1 1`), the translated shader computes two PS5 local invocation indices per host thread directly from `gl_LocalInvocationIndex`:

```text
%idx  = OpLoad %uint %gl_LocalInvocationIndex
%hi   = OpBitwiseAnd %uint %idx %uint_4294967264   ; 0xFFFFFFE0 = ~31 = (idx >> 5) << 5
%base = OpIAdd %uint %idx %hi                      ; 64 * (idx >> 5) + (idx & 31)
%lid0 = OpIAdd %uint %base %uint_0                 ; low-half RDNA2 lane  (0..31 within wave64)
%lid1 = OpIAdd %uint %base %uint_32                ; high-half RDNA2 lane (32..63 within wave64)
```

- **Why this works:** NVIDIA GPUs execute 32-wide warps (`host_sg=32`), whereas PS5 RDNA2 compute shaders often run in wave64 mode with 64-bit `EXEC` masks and 64-lane ballot/shuffle semantics.
- **How the translator projects wave64 onto wave32:** It halves the Vulkan workgroup width (`LocalSize = game_threads / 2`) while keeping the game's `vkCmdDispatch` group count unchanged. Each 32-wide NVIDIA warp emulates one 64-wide RDNA2 wavefront by executing **two simulated PS5 lanes per host thread** (`lid0` and `lid1 = lid0 + 32`) in lockstep.
  - In `2ef93a49`, `lid0` and `lid1` are unpacked into 2D `(x, y)` coordinates via `% 16` and `/ 16 % 16` (reconstructing the game's `16x16x1 = 256` thread workgroup from 128 host threads).
  - In `ba78160c`, `lid0` and `lid1` are unpacked modulo `64` and added to `gl_WorkGroupID.x * 64` (reconstructing the game's `64x1x1` workgroup from 32 host threads), and wave64 ballots are emitted as pairs of `OpGroupNonUniformBallot` calls (`%379`, `%380`).
- **Why replacements declare full `LocalSize`:** Hand-written replacements target native 32-wide host execution directly (1 game thread per host thread, using shared memory like `sh_w64_a`/`sh_w64_b` when cross-warp wave64 reduction is needed), so they declare the full game workgroup size (`256` or `64`). `replcheck.py` therefore reports `LocalSize` differences as a `WARNING` (noting the 2x wave64-projection ratio and `--threads` count) rather than an `ERROR`.

---

## 4. Verified vs. Guessed

### Directly Verified from Sample Files
- Exact bench column layout, CRLF line endings, 70 duplicate shader hashes across 561 records, and `Shared Memory Size` differing from `info` `lds=`.
- Exact `Local Memory Size` baseline of `68719476736` (`0x1000000000`) with 16-byte increments on spilling shaders.
- `zones_block_pro_fight.txt` containing 3 full `drain-stats` windows plus a partial leading block, with 6 zone-costed hashes matching the partial bench file.
- `nsight/regimes_*.txt` using 8-hex hash prefixes, repeating labels across sections, and including `> 8 ms` capture-wide spans (confirmed via `kinds.py` and `drawdiff.py`).
- Wave64 projection arithmetic (`idx + (idx & 0xFFFFFFE0) + {0, 32}`) in both `2ef93a49` and `ba78160c` translations.
- All three verified replacement pairs match identically on `(set, binding)` sets, descriptor kinds, array lengths, image signatures, buffer struct layouts/strides, push-constant layouts, and BDA usage, while differing only in benign/tightening ways (`NonReadable` added on write-only storage images, `GroupNonUniformVote` / `GroupNonUniformArithmetic` / `VulkanMemoryModel` capabilities added, `LocalSize` 2x wave64 projection, and fewer/smaller built-ins and workgroup variables).

### Inferred / Assumed
- **NVIDIA `0x1000000000` high-word in `Local Memory Size`:** Confirmed empirically that all 561 rows have bit 36 set and small multiples of 16 in the low 32 bits; assumed the low 32 bits are per-thread local/spill bytes and bit 36 is a driver metadata/flag bit from `VK_KHR_pipeline_executable_properties`.
- **GA102 SM shared-memory cap (64 KiB):** Assumed standard 64 KiB default Vulkan SM shared memory rather than 100 KiB dynamic carveout; the bench header only reports per-workgroup `max LDS 49152`.
- **`v3float` workgroup memory stride in `2ef93a49_replacement.spvasm`:** `replcheck.py` computes `16 * 12 = 192 B` for `%sh_b1_offset` (`v3float[16]`), totaling 15,908 B; if the compiler pads `vec3` elements to 16 B in shared memory, actual hardware allocation would be 64 B higher (15,972 B, still below the translation's 16,384 B).
- **Nsight frame count:** `regimes.py` notes "all traced frames (3 columns are equal, rows span frames)" without printing the exact frame divisor in `regimes_*.txt`, so `benchdiff.py` reports Nsight costs as capture-total ms rather than guessing a per-frame divisor.
