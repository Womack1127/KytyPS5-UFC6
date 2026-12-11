# Thread_Gpu per-draw hot path: RefreshShaders, RebindBuffers, AcquireRenderTargets, PrepareBindings

Read-only static analysis. Nothing built, nothing run, nothing under src edited.
Source root: <repo>\src\src. Profile: lab\tracy-c43\zones_self.csv.

## Bottom line

The four zones are already heavily memoized. Earlier work added a speculated shader
lookup (GetGraphicsPrograms take_prepared), a cross-buffer cache V2 (OPT3), an image group
memo, per-target reuse, a draw chain, and a TransitInline fast path. What is left per draw
is small. The low-risk findings (1, 2, 3, 5) total about 0.07 to 0.15 us per draw. Findings
4 and 6 could add up to about 0.2 us more, but each is uncertain or high risk. Against about
2.05 us per draw in the four zones and about 3.3 us per draw on Thread_Gpu, per-draw
redundancy here is not the big lever. The biggest levers are outside this angle (see
"Not in scope" at the end).

Two measurement notes matter for the ranking:

- The Tracy self time of RefreshShaders (0.63 us) includes un-zoned callees. GetGraphicsPrograms
  (pipelineCache.cpp:2653) has no KYTY_PROFILER zone, so its body, take_prepared,
  SameGraphicsStageRegisters, CopyVertexInputInfo and VertexTableReadsUnchanged are all counted
  in RefreshShaders self time. Add one zone around GetGraphicsPrograms before optimizing it.
- Frequency numbers below are not measured. Where a finding's size depends on a count, the
  count is named and the way to read it is given.

## Ruled out (already optimized or gated off in the shipped launcher)

- FileSwitch::Exists (debug.cpp:997-1013): throttled to 100 ms, and returns before the clock
  read when the *_OFF_FILE env var is unset. The launcher (launch.c) sets no *_OFF_FILE, so
  it costs nothing in release runs.
- Sampler lookup (descriptors.cpp:2599-2678, samplerCache.cpp:137-155): KYTY_SAMPLER_GROUP is in
  the launcher ON list (launch.c:1079), and SamplerCache::GetSampler has a thread-local recent
  table.
- Image::Transit (image.h:187-200): inline fast path when the layout and access are unchanged;
  TransitInline is in the ON list.
- BufferCache::TouchBuffer (bufferCache.cpp:383-389): already gated by lru_tick == m_gc_tick.
- MarkMipStatsCounter (renderContext.h:83-89): a bit OR, no lock.
- Config accessors used by LogDrawPhase (emulatorConfig.cpp:178-186): plain reads.
- DrawSpeculator take rate: 96% (per HANDOFF), so the GetGraphicsPrograms miss path is rare.

Already tested and rejected (do not re-propose): KYTY_DRAW_MEMO=1 and KYTY_BUFFER_KEEP=1
(HANDOFF-archive-to-20261209.md:699, "Confirmed OFF / regressed"); the draw-scoped
cpu_dirty_gen shortcut (descriptors.cpp:3232-3234, removed in cloud-31f after the black menu
bar); the OPT3 switch set (HANDOFF-archive, 12-08 to 12-09).

---

## Findings (ranked by payoff divided by risk)

### 1. Full reset and re-copy of the vertex input info on every speculated draw

- Where: pipelineCache.cpp:2711 `CopyVertexInputInfo(vertex_info[0], prepared.vertex_info);`
  (inside take_prepared, the hit path). shader.cpp:1024-1025 `CopyVertexInputInfo` opens with
  `ResetVertexInputInfo(target);`. shader.cpp:592-595 `ResetVertexInputInfo` does
  `std::destroy_at(&info); ::new (...) ShaderVertexInputInfo;`. The pixel side is pipelineCache.cpp:2713-2715
  (`pixel_info = prepared.pixel_info;`), and renderDraw.cpp:1904 `state.ps_input_info = {};` zeroes
  the same struct before it is overwritten on the hit path.
- What it does now: every vertex-stage draw on the hit path first placement-news a whole
  ShaderVertexInputInfo, then copies only the used entries. Its NSDMI arrays are
  ShaderBufferResource[32] (16 B each, shaderBindings.h:34-35), ShaderVertexDestination[32]
  (20 B, shaderBindings.h:183-189) and ShaderVertexInputBuffer[32] (24 B, shaderBindings.h:176-181).
  That is about 1.9 KB of zero stores per draw, plus the struct's scalar fields (about 2.1 KB
  total). The pixel struct is about 260 B and is zeroed (renderDraw.cpp:1904) and then fully
  overwritten (pipelineCache.cpp:2714).
- The change: on the hit path, skip the reset. CopyVertexInputInfo already writes every scalar
  and sub-struct field (stage, logical_stage, counts, wave_size, scratch_size_dwords,
  pa_cl_vs_out_cntl, clip_space, mesh, tess, fetch_external, fetch_embedded), and the array
  entries up to the counts. shader.h:344-345 says it "copies the parts of a prepared vertex
  stage input that are read", so entries past the counts are not read. Move `ps_input_info = {}`
  (renderDraw.cpp:1904) into the miss path only, since the hit path overwrites it.
- Estimate: about 1.9 KB of stores per vertex draw. At about 32 B per store cycle that is
  about 60 cycles, roughly 20 ns in the best case. Realistic with the surrounding copies:
  30 to 60 ns per draw, plus about 5 to 10 ns for the pixel zeroing. Total about 0.03 to 0.07 us
  per draw.
- Risk: low. Check that no reader indexes resources[] or buffers[] past resources_num or
  buffers_num, using grep over ShaderVertexInputInfo consumers. The verify mode
  (KYTY_VERIFY_SPEC, pipelineCache.cpp:2717-2738, uses SameVertexInputInfo) already compares
  only the counted fields, which supports the claim.

### 2. Depth-sampled view lookup: linear scan of image.views on every draw that samples the depth image

- Where: renderDraw.cpp:1190-1202 (inside AcquireRenderTargets). For each stage image binding
  that matches the depth image and is a texture, `std::ranges::find(image.views,
  binding.image_view, &CachedImageView::view)` runs, and then `native->info.aspect` is read.
- What it does now: a linear search of the image's view list per matching binding per draw,
  to recover the aspect of a view that was already resolved when the binding was made.
- The change: store the aspect (and the view's index) on the image binding when
  ResolveTexture fills it (descriptors.cpp PreparedBindings::images entries), and read it here.
  Alternatively memoize the last (binding.image_view -> aspect) pair on the depth source.
- Estimate: a search over a few views is about 5 to 15 ns. Runs only on depth-sampled draws
  (shadow and depth-read passes), and at most a few times per such draw. Total about 0.01 to
  0.03 us per draw averaged over all draws. Higher on shadow-heavy frames.
- Risk: low to medium. The view handle must stay valid for the binding's lifetime. That already
  holds for the code path, since the EXIT_IF at 1197 assumes it.

### 4. Vertex table re-read when the speculation's reads_current is not set

- Where: pipelineCache.cpp:2692-2705. The skip happens only under `fast_on && draw->reads_current
  && prepared.vertex_tables.complete`. Otherwise line 2705 calls VertexTableReadsUnchanged
  (shader.cpp:1006-1022), which calls LibKernel::Memory::ReadGuestOnGpuThread (kernel/memory.cpp:1155-1167)
  for each read of the table and compares it with std::equal, up to 256 dwords per read.
- What it does now: when reads_current does not hold, the table words are copied from guest
  memory and compared on every draw. This is inside the RefreshShaders self time.
- The change: validate the table once and skip the compare while the memory tracker reports
  no write to the table's pages. The usable signals are CpuDirtyGeneration (memoryTracker.h:72-74,
  global) and IsPageGpuDirtyHint (memoryTracker.h:77-84). Whether a per-range signal exists is
  not verified. Measure first: add a counter for reads_current misses and for
  VertexTableReadsUnchanged calls, then decide.
- Estimate: unknown until counted. If one read of about 64 dwords runs on, say, 10% of draws,
  that is about 0.02 us per draw. If it runs on most draws, it could approach 0.1 to 0.2 us.
- Risk: medium. A stale "unchanged" makes the wrong vertex fetch, and the read goes through
  the GPU-dirty protocol (kernel/memory.cpp:1161-1166). Keep KYTY_VERIFY_REFRESH_FAST as the
  check.

### 3. Per-draw color export mapping recomputed for every bound color slot

- Where: renderDraw.cpp:1905-1916 (RefreshShaders), which loops over each set bit of
  color_output_mask and calls TextureGetRenderTargetFormat(...).export_mapping. renderDraw.cpp:1882-1891
  (DrawsSmallTarget) loops over all 8 slots on each draw while AsyncPipelinesEnabled() is set
  (renderDraw.cpp:1926).
- What it does now: the export mapping is a function of the render-target format registers,
  which change rarely, yet it is recomputed each draw and then compared again in
  SameGraphicsStageRegisters (pipelineCache.cpp:2499-2530).
- The change: cache the mapping per slot, keyed on the render-target info words (or the
  existing context-register write counter, as ContextUnchanged does in renderDraw.cpp:2001-2004).
  DrawsSmallTarget can use the same key.
- Estimate: one format decode per bound slot, plus the 8-slot scan, is about 10 to 20 ns per
  draw.
- Risk: low. The key must include every register that TextureGetRenderTargetFormat reads.

### 5. shader_data rebuilt from user data on every stage of every draw

- Where: descriptors.cpp:2539 (`prepared.shader_data.clear()`), 2684-2688 (reserve, then a
  push_back loop over `program.bindings.user_data_registers` with indirection through
  `snapshot.user_data[reg - program.user_data_base]`, then resize). RebindBuffers then zeroes
  the tail (descriptors.cpp:3180-3181) and ORs memory offsets into it (3182-3186).
- What it does now: two stages per draw, each rebuilding a short dword array from scratch.
  Needed because RebindBuffers mutates it, so the copy cannot be skipped outright.
- The change: keep the copy, but drop the clear()+reserve() and write the array in place (it is
  already sized; resize() at 2688 is a no-op on the common path). A memcmp of the user data
  against the previous draw could skip the re-pack, but the copy is about as cheap, so the
  saving is small.
- Estimate: about 10 to 20 ns per stage, so 0.02 to 0.04 us per draw.
- Risk: low.

### 6. Cross-buffer cache V2 hit path: KeepReadBinding re-validates every cached buffer on every draw (high risk)

- Where: descriptors.cpp:3206 `uint64_t cpu_dirty_gen = cross_v2 ? cache.CpuDirtyGeneration() : 0u;`
  is read every draw and then discarded (`(void)cpu_dirty_gen;` at 3235 and 3373). The V2 hit
  paths call `cache.KeepReadBinding(...)` at 3236 (table mode) and 3374 (non-table mode).
  KeepReadBinding (bufferCache.h:104-111) checks IsBufferInvalid, IsInBounds and
  IsRegionCpuCleanHint (memoryTracker.h:98-120), then TouchBuffer.
- What it does now: a full CPU-clean check per cached buffer per draw. The code comment
  (descriptors.cpp:3232-3234, 3370-3372) says this was deliberate after the shortcut caused the
  black menu bar (HANDOFF, cloud-31f).
- The change, only if the risk is accepted: (a) delete the dead cpu_dirty_gen read (zero risk,
  saves a single atomic load, about 1 to 2 ns per draw); (b) a per-entry snapshot of
  CpuDirtyGeneration taken before the clean check and reused only while the generation is
  unchanged, with KYTY_VERIFY_CROSS_BUFFER_CACHE as the proof. That is not the draw-scoped
  shortcut that was removed.
- Estimate: IsRegionCpuCleanHint with no dirty slices is a few atomic loads and bit tests,
  about 5 to 10 ns per hit. Per draw that is about 0.05 to 0.15 us if there are 8 to 16 hits
  per draw. The hit count is not in the notes. Read it from the cross-buffer stats
  (rebind_total and rebind_hits, KYTY_STATS_THROTTLE output) before deciding.
- Risk: high for (b), because it is the same family of change that caused the black bar. Low
  for the dead-read removal in (a).

---

## Not in scope, but larger than anything above

The per-draw redundancy in these four zones is small, so the big wins are elsewhere:

- Only a change that removes whole calls per draw pays off at this scale, not a per-call
  micro-saving.
- Launcher defaults, checked in launch.c (ON list, around line 1065-1095): KYTY_DRAW_MEMO,
  KYTY_TABLE_MODE, KYTY_RT_STATE_CHAIN and KYTY_CHAIN_CONTENT_HASH do not appear there. KYTY_DRAW_MEMO
  defaults to off in code (renderDraw.cpp:2145-2151). DrawChainEnabled defaults to on in code
  (renderDraw.cpp:1932-1939). The default state of KYTY_DRAW_TEMPLATE was not checked. Confirm
  the defaults on the shipped run before relying on any of them.
- FindBuffers (0.16 us x2) and RebindBuffers' miss path (NativeStorageBuffer for written
  buffers, descriptors.cpp:3219-3220 and 3358-3359) are the other large per-draw costs. They were
  outside this angle.

## Suggested order

1. Finding 1 (low risk, about 0.03 to 0.07 us). Add the GetGraphicsPrograms zone first so the
   gain can be seen.
2. Findings 2 and 3 (low risk, small).
3. Finding 4, after counting reads_current misses.
4. Finding 6(a), the dead read. Leave 6(b) alone unless the hit count justifies the risk.

Total realistic from this angle: findings 1, 2, 3 and 5 give about 0.07 to 0.15 us per draw,
or about 2 to 5% of the roughly 3.3 us per draw on Thread_Gpu. Findings 4 and 6 could add up to
about 0.2 us more, but they are uncertain or risky. These are static estimates and have not
been measured.
