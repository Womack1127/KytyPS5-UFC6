# Constant-buffer specialization (KYTY_CB_SPECIALIZE)

Patch: `lab\study4\cb_specialize.patch`, a diff against `<repo>\src`. Apply it with
`patch -p1` inside `src`. Off by default. Files: ShaderRecompiler.h/.cpp, ir/ShaderIR.h,
backend/spirv/spirvEmitterInternal.h, backend/spirv/spirvEmitterMemory.cpp,
renderer/pipeline/pipelineCache.cpp, renderer/pipeline/shaderBench.cpp.

## What existed
- `KYTY_BUFFER_SPECIALIZE` (=1, =2) is about V# **descriptors** (strides and formats baked into
  the module or read from shader data). It does not touch buffer **contents**, so there was
  nothing to build on. The shape of this change still follows it: a per-dispatch input selects a
  module.
- Reading guest memory at record time without a drain already exists:
  `ReadShaderGuestMemory` -> `LibKernel::Memory::TryReadGpuCleanBacking`. It works on the GPU
  thread only and fails when any byte is GPU-dirty (`BufferCache::HasGpuDirtyBytes`) or under a
  GPU-written image (`TextureCache::IsRegionGpuModified`). Resource materialization uses it for
  descriptor reads. The specializer and the capture both use it, so they never drain and never
  read back.
- `KYTY_DEBUG_DISPATCH_INPUTS_SAVE` also dumps buffers. It memcpys **every** buffer, including
  the written ones (b6..b9 of 0df40019), and those reads fault and drain. A new capture switch was
  needed.

## Design
Switch: `KYTY_CB_SPECIALIZE` = `1` | `cs` | `a,b,...` (hash prefixes; parsed like
KYTY_SCALAR_CLAMP). Compute shaders only.

Bakeable buffer (`ShaderRecompiler::CbBakeable`): scalar-read, not written, no atomics, no image
alias, not indirect. For each dispatch of a selected shader, `ProgramCache::CbVariant`
(pipelineCache.cpp) does this:
1. **Read.** It reads words [0, min(V# size/4, 4096)) of every bakeable buffer from the V# base,
   through TryReadGpuCleanBacking. If a buffer is GPU-written, unmapped or off a dword, the
   dispatch uses the plain module.
2. **Learn.** The first dispatch's words become the reference, with a mask of "stable" words. Every
   later dispatch clears the mask bits of the words that differ. Words past the current buffer end
   are cleared too, because the guest would read 0 there.
3. **Build.** After 32 dispatches, a variant is translated and compiled on the worker threads.
   It is the same specialization and push layout as the plain permutation, with
   `CompileOptions::baked_constants` = reference words + mask. The pipeline compiles on the
   compute queue. Until both are ready, the plain module runs. Nothing goes into the journal.
4. **Check.** A dispatch uses the variant only while every masked word still equals the
   reference. That check is the same compare as the learning step, a memcmp of at most 16 KiB
   per buffer. A dispatch that differs uses the plain module, narrows the mask and starts a new
   variant. There are at most 4 variants per shader. After that, or when no word is stable, the
   shader is switched off and a log line says so.

Log lines: `cb-specialize: cs <hash> variant N: X of Y words baked after Z dispatches`,
`... used by A of B dispatches` (every 8192 dispatches), and `... off (...)`.

Emitter (`BakedConstRead`, spirvEmitterMemory.cpp): for a `ReadConstBuffer` of a baked buffer
with guest word index `i` (relative to the V# base, before the binding's byte adjustment):
```
in   = i < count && mask[i]            // mask table only when some word is not baked
word = words[min(i, count-1)]          // Private array with a constant initializer (as the format tables)
value = in ? word : <the unchanged uniform/storage read>    // a real branch, so the memory read runs only for unbaked words
```
When `i` is a constant (immediate offsets, or constant once the driver folds or unrolls), `in` and
`word` fold to constants and the memory read disappears. With no baked data, `read()` is emitted
exactly as before (same instructions, same order), so the default modules are byte-identical.

Why it is correct:
- A baked word equals the guest bytes at the V# base + 4i. Those are the bytes the storage
  binding maps at element i + adjustment/4, for i < size/4. That holds because the binding starts
  at the dword-aligned base minus the adjustment, and its range is (size + adjustment) rounded
  down to dwords.
- The word is used only while the guest still holds it (step 4), and only if the GPU did not
  write those bytes (step 1).
- Coherent (GLC) scalar loads are never baked.

## Capture for the bench
`KYTY_DEBUG_CB_CAPTURE=<hash prefixes>` (`KYTY_DEBUG_CB_CAPTURE_COUNT`, default 64): the words
step 1 reads, for the shader's first N dispatches. They go to
`run\_dispatch_dumps\cb_<hash>_<n>_b<i>.bin`, with a console line per dispatch. It reads only
GPU-clean bytes (no drain); a dispatch with a GPU-written buffer prints `unreadable`.

Bench: `KYTY_CB_SPECIALIZE=<hash> KYTY_CB_BENCH=<file>[,<file>...] --shader-bench ... --hash <hash> --time`
bakes those files, each into buffer `<i>` from its `_b<i>` suffix. Words that differ between
files of the same buffer stay memory reads, the same as at run time. `KYTY_CB_BENCH=test` bakes 64
dummy words (every other one) into every bakeable buffer of every selected shader. It is the
emitter's validity check over all shaders.

## Checks (study build, journal of 2026-12-05 evening, 1104 records)
- **Defaults are byte-identical.** `lab\study3\base.txt` no longer matched: the user's newer engine
  rebuilt the journal (new key, records renumbered). So the reference was taken fresh. I put the
  unmodified files back into the study tree, built it and ran `orig.txt`; then built with the
  patch and ran `default.txt` (switch off). Both were `--time --validate` over all stages:
  **1100/1100 records have the same spirv_xxh3, all val=ok** (`cmphash.py orig.txt default.txt`).
- **The emitter path is valid on every compute shader.**
  `KYTY_CB_SPECIALIZE=cs KYTY_CB_BENCH=test --stage cs --validate`: 677/677 val=ok. 597 of them
  have a bakeable buffer and changed (`test.txt`).

## 0df40019 estimate (driver stats, RTX 3090)
I had no live data, so `synth.py` makes "captured-style" b0 files. Words 0..67 differ between the
two captures, like per-frame matrices. The PCF tap table (68..547) and the kernel configs
(548..555: count N, start, row stride, for both selector values) stay the same. The shader reads
b0 at fixed offsets (0..32, 64..66, 558), at table offsets that depend on the loop counter, and
at the config, `548 + 4*sel`. `sel` is bit 13 of a per-light flags word,
`b4[readfirstlane(per-pixel light index)*32 + 8]`. So the loop count depends on the data even
with everything baked.

| module | registers | binary |
|---|---|---|
| plain (switch off) | 110 | 26112 |
| variant, table+config baked, matrices not (N = 2, 4, 8 all the same) | 108 | 29184 (+12%) |
| variant, all of b0 baked (one capture; too optimistic, the matrices change) | 101 | 25856 (-1%) |
| probe: variant + `sel` forced to 0 (`fixsel.py`) | 106 | 28160 |
| probe: + loop exits as native branches (`nativeloop.py`) | 103 | 27392 |
| probe: + spirv-opt -O | 102 | 27648 |
| probe: literal loop count 2 / 4 / 8 + native exits | 103 / 106 / 106 | 26880 / 27264 / 27264 |

Probes are SPIR-V edits compiled with `bench-spvswap.exe`. It reproduces the study build's
plain and variant numbers exactly.

What this shows:
- **The driver does not unroll this loop**, not even with a literal count of 4 or 8 and plain
  branches. The binaries for N = 2/4/8 are identical. So the 8 table reads per iteration never
  become immediates.
- **Loads from the constant-initialized Private tables do not constant-fold**, even at constant
  indices (spirv-opt -O leaves them too). The table form works and is valid, but it only saves
  the bounds compare/select. The mask lookup and the branch cost more code than they save.
- **Occupancy:** 110 and 108 registers both give 18 warps/SM. 101..104 would give 19. Only the
  unrealistic "everything stable" case crosses that line.

**Estimate for 0df40019: no measurable gain. It is probably slightly slower (+12% code, same
occupancy).** The idea fails here because the hot loop's bound comes from per-light data, and
NVIDIA does not fold or unroll what is left.

## Status / what a fight would need
- Not worth porting for 0df40019 on these numbers. The patch is complete, off by default and
  byte-identical when off. It can stay on the shelf.
- If the user wants real data anyway: `KYTY_DEBUG_CB_CAPTURE=0df40019` (cheap, no drain) and look at
  how many b0/b4 words stay the same across `_dispatch_dumps\cb_*`. If b0 turns out fully stable,
  the "all baked" row applies: 101 registers, 19 warps. That would be worth one
  `KYTY_CB_SPECIALIZE=0df40019` fight. Watch the `cb-specialize:` log lines for the hit rate.
- Not tried: the other hot shaders (0e9d8b7f, 5a05e4de, 37eda09a, 2ef93a49, c45d30e2). The bench
  numbers would only mean something with captured data:
  `KYTY_DEBUG_CB_CAPTURE=0e9d8b7f,5a05e4de,37eda09a,2ef93a49,c45d30e2` in the same fight collects
  it. Then use `KYTY_CB_SPECIALIZE=<hash> KYTY_CB_BENCH=<files>` with `--hash <hash> --time`.
- A better variant, if this is pursued: fold baked words with **immediate** offsets into IR
  immediates before constant propagation. That gives true constants with no Private table, and
  derived math folds in the translator. Dynamic-offset reads would stay as plain loads (no table,
  no branch). That removes the +12% code. It would not help 0df40019's loop.
- Cost when on: per dispatch of a selected shader, one GPU-clean read and compare of up to 16 KiB
  per bakeable buffer. Use hash lists, not `cs`.

Files: `cb_specialize.patch`, `bench.sh` / `guarded.sh` (yields to the game), `cmphash.py` /
`cmpset.py`, `synth.py`, `fixsel.py`, `nativeloop.py`, bench outputs `orig.txt`, `default.txt`,
`test.txt`, `h_*.txt`, `hot.txt`.
