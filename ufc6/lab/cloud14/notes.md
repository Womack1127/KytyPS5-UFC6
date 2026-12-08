# cloud-14: BDA Capture Mode, `bdabench.cpp`, and `cloud-11` Shader Review

## 1. Engine Capture Mode (`engine_capture.patch`)

### Environment switches (debug only, off by default)
- `KYTY_DEBUG_BDA_CAPTURE=<16-hex hash>[,...]` — comma-separated compute shader hashes to capture (e.g. `KYTY_DEBUG_BDA_CAPTURE=ba78160c39d50f77`). When unset, `ShouldCaptureBdaDispatch` hits a single `[[likely]]` empty-vector return with zero stalls or allocations `[verified: engine/renderCompute.cpp]`.
- `KYTY_DEBUG_BDA_CAPTURE_EVERY=<n>` — capture interval after the first two dispatches (default `200`). Dispatches `#0` and `#1` are always captured, then every `n`-th (`200, 400, ...`).

### How it works (`engine/bufferCache.h`, `engine/bufferCache.cpp`, `engine/renderCompute.cpp`)
1. **Hook point in `RenderExecutor::DispatchIndirect`:** Right after `m_dispatch_groups->Record(...)` (when `thread_dimensions` is set) and right before `ChainDeps` / `CommitBindings` `[verified: engine/renderCompute.cpp:2320-2356]`.
   - Why here? When `COMPUTE_DISPATCH_INITIATOR_USE_THREAD_DIMENSIONS` is set, `DispatchThreadGroups::Record` runs a tiny compute pass on the GPU that converts guest thread counts in `(args_buffer, args_offset)` into Vulkan group counts in `(records, groups_slot)` **and** patches the thread extents into `bindings.shader_data_buffer` (`shader_data[2..4]`). Flushing and reading back *after* `m_dispatch_groups->Record` captures the exact GPU-written `indirect_args`, `dispatch_groups`, and final `shader_data` words.
   - For a captured dispatch only, compute chaining is disabled (`chain = false`) and `dispatch_buf` is re-acquired via `m_context.GetCommandScheduler().Current()` after the pre-dispatch flush.
2. **Read-only GPU page snapshots (no `MemoryTracker` side effects):**
   - `BufferCache::DebugReadVulkanBuffer` and `BufferCache::DebugReadGuestPages` copy directly from live Vulkan `Buffer` handles into temporary `MemoryUsage::Download` staging buffers (chunked at 64 MiB), wait on `m_scheduler.Wait(m_scheduler.CurrentTick())`, and `Invalidate()` — without calling `BufferCache::ReadMemory()`, so `MemoryTracker` dirty bits and CPU backing pages are never altered `[verified: engine/bufferCache.cpp:3257-3261]`.
3. **Page discovery (before the dispatch):**
   - Scans `shader_data` for 48-bit guest pointers and adds their owning `BufferCache` ranges (`DebugFindOwnerRange`).
   - Reads the 256-byte AS header at `H = u64(shader_data[0]) | (u64(shader_data[1] & 0xffff) << 32)` from GPU memory:
     - If `H[0..7] == "PSR_BVHL"` (`0x5f525350`, `0x4c485642`), adds `[H, H + head[4..5])` (same magic/size convention as `PrefetchBvhs` `[verified: engine/renderCompute.cpp:67-88]`).
     - Explicitly adds `ba78160c`'s `V#1` (work queue, `H+72/128`), `V#2`/`V#3` (node pool, `H+32/88`), Parent-Link prefix (`[node_base - 4*node_recs, node_base)`), and `V#4` (atomic counters, `H+56/116`) in case any sub-buffer lives in a separate `BufferCache` allocation.
   - Filters all ranges through `m_page_table` (`DebugCollectMappedPages`) so only currently mapped 16 KiB pages are read back.
4. **After the dispatch:** Right after `OnCommandRecorded()`, `FinishBdaCapture` reads back the exact same page list and writes `_meta.bin`, `_in.bin`, and `_out.bin`.

### Trade-off: base-address / header range snapshot vs. `get_bda_pointer` instrumentation
- **Why range snapshot was chosen:** `get_bda_pointer` instrumentation only learns which pages were touched *after* the dispatch has already overwritten them in place. Capturing *before* bytes via instrumentation would require either snapshotting all mapped VRAM (gigabytes per dispatch) or replaying a second identical dispatch. The header/base-address snapshot captures exact *before* and *after* bytes in a single pass with zero translator/SPIR-V changes, and `bdabench` immediately flags any missed page via `fault_buffer` (non-zero fault bits).
- **Trade-off:** A completely new BDA shader that dereferences multi-level indirect pointers across *different* `BufferCache` allocations (not under a `"PSR_BVHL"` header) could miss a second-level allocation; if `bdabench` reports non-zero `fault_buffer` bits, those exact page indices tell you which range to add.

---

## 2. Dump File Format (`_dispatch_dumps\<hash>_<n>_{meta,in,out}.bin`)

1. **`<hash>_<n>_meta.bin`**:
   - Fixed 64-byte `BdaDumpHeader` (`magic = 0x42444131` `'BDA1'`, `version = 1`, `shader_hash`, `dispatch_index`, `page_size = 16384`, `thread_dimensions`, `indirect_args[3]`, `dispatch_groups[3]`, `local_size[3]`, `shader_data_count`, `page_count`, `reserved`).
   - Followed by `uint32_t shader_data[shader_data_count]`.
   - Followed by `uint64_t page_vaddrs[page_count]` (sorted, unique 16 KiB-aligned guest VAs).
2. **`<hash>_<n>_in.bin`**: `page_count * 16384` bytes of pre-dispatch GPU memory in `page_vaddrs[]` order.
3. **`<hash>_<n>_out.bin`**: `page_count * 16384` bytes of post-dispatch GPU memory (live-game reference).

---

## 3. Building and Running `bdabench.cpp`

Build with `clang-cl` using the same flags as `harness/build_hair.cmd`:
```cmd
clang-cl.exe /nologo /O2 /std:c++20 /EHsc -I <Vulkan-Headers>\include bdabench.cpp /Fe:bdabench.exe
```

Assemble the Pro translation and compile the replacement:
```cmd
spirv-as --target-env vulkan1.3 shaders\spv_ba78160c39d50f77_pro.spvasm -o ba78160c_pro.spv
glslang --target-env vulkan1.3 -V shaders\ba78160c39d50f77_cloud11.comp -o ba78160c_cloud11.spv
```

Run verification + benchmark:
```cmd
bdabench.exe ba78160c_pro.spv ba78160c_cloud11.spv _dispatch_dumps 0 11
```
- Optional 6th argument `[hash_hex]` overrides the default `ba78160c39d50f77`.
- `bdabench` allocates a device-local 768 MiB `bda_pagetable` (binding 51, `100,663,296 + 1` entries) and 12 MiB `fault_buffer` (binding 52), maps each captured page to its BDA device address and entry `100,663,296` to a zero page, binds `shader_data` (binding 54), prints `VK_KHR_pipeline_executable_properties` register stats for A and B, runs `A, A, B, B` from fresh restored inputs, checks `A vs A`, `B vs B`, `A vs B`, `A vs _out.bin`, and `fault_buffer`, and times `runs` iterations with GPU timestamps.

### Order-dependent writes analysis (`shaders/rdna_ba78160c39d50f77.txt`)
All three written regions of `ba78160c39d50f77` are **mathematically deterministic** `[verified]`:
1. **Internal BVH box nodes (`V#2`, `0x20fc`, `0x3f78`):** Written only by the single 4-lane quad whose `BUFFER_ATOMIC_ADD` counter reaches `0`, after all child nodes are complete; child reductions iterate in fixed order.
2. **Atomic refit counters (`V#4`, `0x0288` `BUFFER_ATOMIC_ADD`, `0x3fb0` `BUFFER_ATOMIC_OR`):** Addition is commutative; every completed node's byte reaches `0` and is restored by `atomicOr` to its fixed non-empty child count (`1..8`).
3. **Root AABB (`V#5`, `H+152..175`, `0x4e54`, `0x4e60`):** Written once by lane 0 of the unique quad that reaches root node `0`, reducing root blocks `0` and `1` with commutative `NMin`/`NMax`.

Because there are no append lists or scheduling-dependent races, `bdabench` checks **bit-exact equality** across all pages and also breaks down any diffs by region (`root_aabb`, `nodes`, `counters`, `other`) plus max abs/rel float error.

### Known limits
- `bdabench` allocates ~780 MiB of VRAM for the full `bda_pagetable` (768 MiB) + `fault_buffer` (12 MiB), plus `2x` the captured BVH size; fine on an RTX 3090 (24 GiB).
- `engine_capture.patch` hooks `DispatchIndirect` only (all 517 logged dispatches of `ba78160c39d50f77` in `info/dispatch_inputs.txt` are indirect).
- `clang-cl` and `glslang` are not installed in this Linux VM, so `engine_capture.patch` (dry-run verified with `patch --dry-run -p1`) and `bdabench.cpp` should be compile-checked on Windows with `clang-cl`.

---

## 4. Part 3: Review of `shaders/ba78160c39d50f77_cloud11.comp` vs. `rdna_ba78160c39d50f77.txt`

Overall the algorithm, 18-bit sign-magnitude ordering (`sm18_ord`), quantization (`quantize_sm18`), conservative dequantization (`dequantize_sm18`), 64-byte bit-packing, and `get_bda_pointer` match the RDNA2 disassembly closely. Watch these specific items if `bdabench` reports any difference:

1. **Early `return` on partial tail quads (`cloud11.comp:638`) `[verified]`:**
   - `if (gid >= shader_data.d[2] || ...) return;` causes lanes `c >= (dispatch_x & 3)` to exit if `dispatch_x` is not a multiple of 4.
   - Subsequent `quad_max_u32` (`:102-106`), `subgroupShuffle(..., prev_lane)` (`:502-505`), and `quad_nmin`/`quad_nmax` (`:801-806`) would then shuffle from exited invocations (undefined in SPIR-V).
   - In `info/dispatch_inputs.txt`, all logged `args` are multiples of 4 (`4, 56, 60, 64, ...`), so this is likely dormant in UFC 6, but worth checking first if a non-multiple-of-4 dispatch ever appears.
2. **Unconditional 15-dword read in `decode_root_child` (`cloud11.comp:602-604`) vs. conditional loads (`0x4090..0x4bd8`) `[verified]`:**
   - RDNA only loads dwords `2..15` of root blocks `0` and `1` when `flag != 3` (`0x41cc`, `0x47f0`). `cloud11.comp` calls `load_box_block` (all 15 dwords) before checking `fl == 3u`. On mapped BVHs this is identical; only an unmapped page boundary inside root block `0`/`1` could produce an extra `fault_buffer` bit.
3. **`FLAT_LOAD_DWORD` at `cur_node == 0` (`cloud11.comp:774-775`) vs. `0x3ff8` `[verified]`:**
   - RDNA executes `FLAT_LOAD_DWORD` at `node_base - 0` even when `cur_node == 0` (discarding the result at `0x4004`). `cloud11.comp` skips the load when `cur_node == 0`, which avoids a redundant walk and only differs in `fault_buffer` if `node_base` itself were unmapped.
4. **32-wide vs. 64-wide `bda_fault_seen` and `loop_guard` scope (`cloud11.comp:397, 716`) `[verified]`:**
   - Because `cloud11.comp` runs `LocalSize 64` (two 32-wide subgroups) instead of projected wave64 (`LocalSize 32`), `subgroupAny(bda_fault_seen != 0u)` aborts only the faulting 32-lane half-wave rather than all 64 lanes. On fault-free runs (`fault_bits == 0`) this has zero effect.
5. **Single-quad assumption in root AABB epilogue (`cloud11.comp:801-808`) vs. shared `lds[1728..1751]` (`0x47a0..0x4e48`) `[verified]`:**
   - `cloud11.comp` reduces root AABB per 4-lane quad (`quad_nmin`/`quad_nmax`) with zero LDS. In any valid BVH tree, root node `0` is unique so at most one quad ever sets `reached_root = true`; only corrupt multi-root data would differ.
6. **Header `w0, w1` cached across `process_node_half` (`cloud11.comp:286-287, 514-515`) vs. re-read at `0x1de8`/`0x3c60` `[verified]`:**
   - RDNA re-loads `w0, w1` before storing the refitted 64-byte node; `cloud11.comp` reuses the `w0, w1` loaded at the start of `process_node_half`. Safe because the quad exclusively owns `cur_node` after its atomic counter hits `0` (could only differ on corrupt data where two quads refit the same node concurrently).
7. **Potential dead-work optimization (`cloud11.comp:774`):**
   - `if (c == 0u && !is_root)` still loads `parent_word` even when `ready == false`; changing to `if (c == 0u && ready && !is_root)` saves an unnecessary BDA walk for already-finished quads.
