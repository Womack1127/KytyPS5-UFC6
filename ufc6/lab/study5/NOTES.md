# Study 5: hand-written 0df40019f205c72d (UFC 6 tiled shadowed-light resolve) + KYTY_SHADER_REPLACE

## Files
- `0df40019f205c72d.comp`: the GLSL replacement. `0df40019f205c72d.spv`: glslang build of it
  (`glslang --target-env vulkan1.3 -V`).
- `replace\0df40019f205c72d_<xxh3>.spv`: the same SPIR-V named for the hook (one file per translation it
  was verified against, see below).
- `shader_replace.patch`: the hook, against `<repo>\src` (`patch -p1` inside `src`).
  One file: `src/graphics/shader/recompiler/ShaderRecompiler.cpp` (LF).
- `harness\pcfbench.cpp` (+ `build.cmd`, `pcfbench.exe`): standalone Vulkan harness. Runs two SPIR-V
  modules on the same synthetic inputs, compares every output, times both with GPU timestamps.
- `spvpretty.py`: SPIR-V text -> readable pseudo-code (folds the guarded load idiom, inlines).
- `build-study2-ff.cmd`: `build-study2.cmd` plus `-DFFMPEG_PREBUILT_DIR` (the copied tree has no git
  metadata, so CMake tried to download FFmpeg with an empty SHA; the package is copied from the main build).

## What the shader does
It is not a plain PCF pass: it is the tiled shadowed-light *mask builder*. One workgroup = one guest
wave = one 8x8 pixel tile. Buffers (cb = b0, a constant buffer; all byte offsets come from the push words):
- b0 constants: [0..15] inverse projection rows, 16/17 1/width 1/height, 19 receiver bias, 20 atlas size,
  22 texel size, 25 group-x stride, 27 light slots per tile, 28/30/31 tile-list shifts/mask, 32+4*cb[66]
  tile-list start, 64/65 screen limits, 68..547 PCF kernel table (float4 entries), 548+4s / 549+4s /
  550+4s kernel config s (N, table start, row pitch), 558 mask capacity; material frame rows 178+3m..
  at dynamic stride (push word 3).
- b1 tile list, b2 lights per tile, b3 light indices (bytes), b4 lights (128 B: pos, 1/r, bias, kernel
  select bit 13 of dword 8, shadow index, direction), b5 shadow blocks (208 B: 4x4 matrix, strength 19,
  cone 20/21, depth 22/23, atlas offset 24/25, atlas scale 50/51).
- images: image_3[0] depth (R32), image_3[1] normal + material id, image_24 8192^2 D16 atlas + compare sampler.
- outputs: b6 [1] global mask-slot counter (atomic), b7 64-byte masks, b8 per-tile records
  `slot | light << 22` (slot 0x3fffff = no mask), b9 record count per tile.

Per tile:
1. tile from the tile list; pixel = tile*8 + lane; depth fetch; lanes with depth < FLT_MIN or outside the
   screen are "out"; if every lane is out the wave exits (nothing written).
2. view position P from depth (4 fma rows, 1/w), normal from image_3[1] rotated by a 3x3 material frame
   (row picked by min(2*cvt(3*n.w+0.5) + (n.z > 0.5), 5)).
3. for each light of the tile (uniform loop): attenuation = (1-(r*d2)^2)^2 / max(1e-4, d2+bias) *
   cone^2; lit = atten >= FLT_MIN. If any lane is lit: project P with the light's matrix, receiver depth
   (two reciprocals), N.L sign flips the bias, then an NxN PCF in 2x2 DrefGathers (N/2 x N/2 taps),
   each tap weighted with 16 kernel-table floats (4 per gather texel, bilinear-combined in-shader).
   Shadow factor f = 1 + cone2*((1 + s19*(pcf-1)) - 1) (1.0 when unlit or outside the light frustum).
4. wave votes: if every lane has f < 0.01 the light is dropped; else if every lane has f > 0.99 a record
   with slot 0x3fffff is appended; else lane 0 allocates a mask slot (atomicAdd b6[1]) and, if it fits in
   cb[558], each pixel's byte round(255 f) is packed by quad shuffles and written to b7 (16 dwords).
5. lane 0 writes the record count to b9.

## Where the translation lost time
- 16 kernel-table loads per tap per thread (storage loads with a loop-variant address: one LSU op each,
  the uniform view cannot take them) next to 2 gathers.
- every guest exec mask became selects on both lanes; every scalar branch = several ballots.
- per access: bounds guard (compare, UMin, select) and ArrayLength.
- 110 registers, but with 32-thread workgroups GA102 caps residency at 16 blocks = 16 warps/SM anyway,
  so registers below 128 do not change occupancy here; instruction count and LSU traffic do.

## What the replacement changes (same interface, same math)
- Same layout: set 0 b0 = 10 storage buffers, b3 = 2 sampled images, b24 = 1 sampled image, b49 = 1
  sampler, 128-byte push block, 32 threads, lanes t / t+32 per thread (so the quad shuffles and lane-0
  roles stay in one subgroup), SignedZeroInfNanPreserve 32 like the translation.
- The constant-buffer prefix (dwords 0..575: kernel table + configs) is copied once per workgroup into
  shared memory (2.3 KB) the first time a light needs PCF; taps read four 16-byte LDS vectors instead of
  16 global loads. A per-light uniform check falls back to the original global loads (exact same index
  arithmetic) if a kernel reaches past the cached prefix.
- Scalar control flow is plain uniform code (subgroupAll/Any for the guest's wave votes, one atomic by
  thread 0, subgroupBroadcastFirst, subgroupShuffleXor 1/2 for the byte packing).
- PCF per pixel only for lit pixels (`if (lit)` around the gather; the translation gathered for all
  and discarded with selects). Unlit results were never observable, so this is exact.
- Float ops are the translation's, op for op: same fma/mul/add DAG and order, explicit denormal flush
  before rcp/rsqrt/sqrt, v_max_f32 (+-0 AND, NMax), v_cvt_u32/i32 saturation chains, 0.99999994 clamps.
  Every guarded load keeps the `< 2^29-64` guard and every byte address the `>= base ? : 2147483392` clamp.
- Kept dynamic: light count and kernel size N come from data (no unrolling; N unknown in practice).

## Equivalence evidence (offline, synthetic inputs)
`harness\pcfbench.exe <a.spv> <b.spv> <config> <runs>` builds both modules with the translator's exact
interface (robustBufferAccess + robustness2, required subgroup size 32), fills one synthetic scene
(2560x1440 = 320x180 tiles, random depth/normals with sky holes, 256 lights with random kernels, an
8192^2 D16 atlas with random depths, LESS_OR_EQUAL compare sampler, nonzero per-buffer offsets and a
row stride in the push words) and compares, after one dispatch each:
- b6[1] (mask slots allocated), every b9 count, every b8 record (light index + full/slot flag),
- every b7 mask, matched by content per record (the atomic gives slots in a nondeterministic order across
  workgroups, also between two runs of the original).
Configs: 0 = typical (N 4 and 6, up to 8 lights/tile), 1 = heavy (N 8, up to 16 lights/tile),
2 = kernel table placed past the cached prefix (forces the global-load fallback path),
3 = one tile, 16 lights, mask capacity 16 (exercises the overflow branch: slot >= capacity).
Reference A is the game's own translation of record 998 (`lab\study3\dump_base\spv_0df40019f205c72d_r998.spv`,
translation XXH3 7f874426ae77106a, the current game switches).

Result (`final_bench.txt`, A = r998 translation, B = `0df40019f205c72d.spv`, RTX 3090, 9 runs, median GPU time):

| config | records (masks) | mismatches | A ms | B ms | change |
|---|---|---|---|---|---|
| 0 typical | 220383 (32298) | 0 | 0.720 | 0.428 | -41% |
| 1 heavy | 440078 (53113) | 0 | 1.835 | 0.885 | -52% |
| 2 fallback path | 221077 (42302) | 0 | 0.718 | 0.519 | -28% |
| 3 capacity 0 (all overflow) | 220297 (0, counter 36377) | 0 | 0.741 | 0.435 | -41% |

Driver stats (VK_KHR_pipeline_executable_properties): A 110 registers, 26112 B binary, no shared memory;
B 114 registers, 25600 B binary, 2304 B shared. Occupancy is equal (16 warps/SM, block limit).

Variants tried (same harness, all bit-exact): v1 = `if (lit)` around each tap's gather: 128 registers,
0.515 / 1.164 ms (configs 0/1). Light record cached in shared memory too: 125 registers, 0.577 / 1.279 ms.
Final (= `e1`): gathers for every pixel of a lit wave, accumulators kept with selects on `lit`
(no divergent branches in the tap loop): 114 registers, 0.428 / 0.885 ms.

Caveat: the inputs are synthetic (random geometry, lights and kernels). Bit-exact on four configs, but
not yet checked on a captured game frame; `KYTY_DEBUG_DISPATCH_INPUTS` dumps of this dispatch from a
fight would let the harness run on real data.

## Hook and how to switch it on
`shader_replace.patch` adds `ApplyShaderReplacement()` to `ShaderRecompiler.cpp`, called in
`CompileProgram` right after SPIR-V emission (game pipeline cache, replay and `--shader-bench` all go
through it). With `KYTY_SHADER_REPLACE` unset it returns at once (static getenv); nothing else changes.
With `KYTY_SHADER_REPLACE=<dir>`:
- files named `<shader hash 16 hex>_<translation XXH3-64 16 hex>.spv` in `<dir>` are listed once;
- a guest shader whose hash is listed has its emitted SPIR-V hashed (same XXH3 as the bench's
  `spirv_xxh3` column); only a file whose name carries that exact translation hash replaces the module.
  Any translator or switch change gives a new hash, so a stale file is never used (logged as `kept`);
- the swap is logged: `shader-replace: 0df40019f205c72d translation 7f874426ae77106a -> <file>`.

To use: `patch -p1 < ..\lab\study5\shader_replace.patch` inside `src`, build, then start with
`KYTY_SHADER_REPLACE=<repo>\lab\study5\replace` plus the usual switches
(`KYTY_UNIFORM_BUFFERS=1 KYTY_WAVE64_PROJECTION=1 KYTY_HALF_UNIFORM=1`; translation 7f874426ae77106a).
Kyty keeps no SPIR-V cache: every pipeline (game, replay, bench) is translated through `CompileProgram`
at startup, and `_PipelineCache\PPSA23566.bin` is the driver's VkPipelineCache, keyed by module
content, so switching the replacement on or off needs no cache clearing.

## Switch off = byte-identical (`run_checks.sh`)
Both builds come from the study2 tree (identical to main `src` apart from the patch):
`kyty_emulator_nohook.exe` (main's ShaderRecompiler.cpp) and `kyty_emulator.exe` (with the hook).
On one snapshot of the current `PPSA23566.shaders` (1104 records; 1100 translated, 4 skipped by replay
checks) with the game switches, `--validate`: `bench_nohook.txt` vs `bench_base.txt` have the same
spirv_xxh3 on all 1100 rows (`python -I cmp_xxh3.py bench_nohook.txt bench_base.txt`), 1100 val=ok each.
(`lab\study3\base.txt` was made from an older cache, 1116 records, so record-by-record it no longer lines
up; 0df40019 itself still translates to 7f874426ae77106a, as in study3.)

## Switch on
`bench_replace.txt` (`KYTY_SHADER_REPLACE=...\replace --hash 0df40019 --validate --time`): logs
`shader-replace: 0df40019f205c72d translation 7f874426ae77106a -> ...`, val=ok, driver 114 registers.
With `KYTY_UNIFORM_SCALARS=1` the translation is 971c3938bb3b5a06 (`dump_scalars`, 107 registers); the
harness gives 0 mismatches against it on all four configs (`final_bench_scalars.txt`), so `replace\` holds
the same module under both names.
