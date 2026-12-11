# 02 - Guest memory tracking and buffer/texture validation (read-only)

Scope: how the emulator decides a guest buffer or texture is still valid, and where per-draw
validation could be batched or amortized. Source read only; nothing built, run or edited.
Numbers below are from the Tracy self times in lab\tracy-c43\zones_self.csv and the counters
recorded in lab\HANDOFF.md. No new profile was taken, so every saving is an estimate from code
shape and must be measured before it is trusted.

## What the code does today (baseline)

The validation chain per guest read binding is already lock-free and short:

- `MemoryTracker::IsRegionCpuCleanHint` (src\src\graphics\host_gpu\memoryTracker.h:98-131) does one
  `m_regions[index]` atomic load per tracker region the range touches, one `CpuDirtySlices()` atomic
  load, and, only when a slice is dirty, `PagesCpuCleanHint` (per-page words, memoryTracker.h:146-158).
  It takes no lock.
- `BufferCache::KeepReadBinding` (renderer\cache\bufferCache.h:104-111) adds an in-bounds check and
  `TouchBuffer`. `TouchBuffer` (renderer\cache\bufferCache.cpp:383-389) already dedupes per GC tick
  (`buffer.lru_tick != m_gc_tick`), so the LRU is not touched per draw.
- The V2 cross-buffer cache (descriptors.cpp:2845-2850 gate; RebindBuffers at 3169) hands the Find
  slot to the Rebind pass with no V# re-decode, and checks `map_generation`, `buffer_set`,
  `image_set` before calling `KeepReadBinding`.

So each validated buffer costs roughly a dozen atomic loads plus a few compares. That is unlikely to
be the bulk of RebindBuffers' 0.38 us per draw by itself. The notes say about 24 % of rebinds
(`rebind 75.8 %` kept, lab\HANDOFF.md, 2026-12-11 "CROSS_BUFFER_CACHE_V2 menu black bar" entry) take
the slow path. That miss path is the likelier cost, and it is only counted, not timed.

## Ranked findings

### 1. Split the RebindBuffers miss path before optimizing the hit path (highest value, no risk to build)

- File: `src\src\graphics\host_gpu\renderer\pipeline\descriptors.cpp:3236-3244`, `3260-3267`,
  `3374-3384`, `3399-3408`, and `5906-5913`.
- Current behavior: when the cached entry fails, the code increments `miss_dirty` and falls through
  to the full FindBuffers/ObtainBuffer path:

  ```cpp
  if (cache.KeepReadBinding(centry->id, centry->address, centry->clamped_size)) {
      ...
  } else {
      g_cross_buffer_cache_stats.miss_dirty++;
  }
  ```

  `miss_dirty` lumps together a buffer that became CPU-dirty, a buffer that was merged or deleted,
  and a buffer whose `IsInBounds` failed. The per-reason split exists only for the `buffer_set` and
  `map_generation` checks above it (e.g. the `centry->map_generation == cross_map_gen` test at
  descriptors.cpp:3218), and those misses are not separated from the KeepReadBinding miss.
- The change: add separate counters for (a) `IsBufferAlive` failure, (b) `IsInBounds` failure, (c)
  `IsRegionCpuCleanHint` false (really CPU-dirty), (d) image set change, and time the slow path with
  the existing `KYTY_PROFILER_BLOCK` style. Run one replay (`KYTY_CROSS_BUFFER_CACHE_V2=1`, stats on)
  to see which one dominates the ~24 % misses. Only then pick the fix. If (c) dominates, the real
  fix is in ObtainBuffer's clean path (bufferCache.cpp:3823), not in validation.
- Estimated saving: unknown until split. The miss path is the only place a full `ObtainBuffer` /
  `FindBuffers` is repeated, so it is the likely bulk of the 0.16 us FindBuffers + part of the
  0.38 us RebindBuffers per draw. Treat as the first measurement, not a patch.
- Correctness risk: none (counters only).

### 2. The per-draw CPU-dirty generation in RebindBuffers is loaded and thrown away

- File: `src\src\graphics\host_gpu\renderer\pipeline\descriptors.cpp:3206`, `3233-3235`, `3370-3373`;
  generation producers `src\src\graphics\host_gpu\regionManager.h:249` and `:271`; reader
  `src\src\graphics\host_gpu\memoryTracker.h:72-74`.
- Current behavior: the code reads the generation once per call and then discards it:

  ```cpp
  uint64_t   cpu_dirty_gen = cross_v2 ? cache.CpuDirtyGeneration() : 0u;
  ...
  // Always verify IsRegionCpuCleanHint via KeepReadBinding (exact ObtainBuffer
  // clean check) instead of a draw-scoped cpu_dirty_gen cache, so concurrent CPU
  // writes can never skip SynchronizeBuffer.
  (void)cpu_dirty_gen;
  ```

  The comment records why: a draw-scoped skip caused the menu black bar (lab\HANDOFF.md, 2026-12-11).
  The stats line `fast-clean=0` in that entry is 0 only because the shortcut was removed, so it does
  not show what a shortcut would hit.
- The change: if a skip is still wanted, make it per entry and per region, not global. Store
  `centry->clean_gen` loaded (acquire) before `IsRegionCpuCleanHint` is evaluated, and skip only that
  call when the producing region's generation is unchanged. The producers are
  `regionManager.h:249` (ChangeState<Cpu,true>) and `:271` (MarkCpuDirtyUnlessGpuDirty), both of which
  bump after setting the bit and before `UpdateProtection` lifts protection, so a skip is sound only
  if every clean-to-dirty transition bumps the same counter. The global counter is almost certainly
  bumped every few microseconds during a fight by unrelated CPU writes, so the hit rate would be low;
  a per-RegionManager counter is needed for the skip to matter.
- Estimated saving: skipping 3-6 atomic loads per buffer, about 9 buffers per draw. Upper bound
  roughly 10-20 % of RebindBuffers self time, probably less, since the loads are cheap. Low value
  compared with finding 1.
- Correctness risk: high. This is exactly the path that produced the black menu bar. Every
  clean-to-dirty path must bump the counter, including any that set `m_cpu_dirty` without going through
  `ChangeState`/`MarkCpuDirtyUnlessGpuDirty`. Do not ship without KYTY_VERIFY_CROSS_BUFFER_CACHE and an
  in-game menu check.

### 3. Image group validation is invalidated by a global epoch that any CPU write to a tracked image page bumps

- File: `src\src\graphics\host_gpu\renderer\image\image.h:49-50` (`BumpImageCleanEpoch`),
  `image.h:264-273` (`InvalidateCpuWrite`, same-page branch bumps the epoch);
  `src\src\graphics\host_gpu\renderer\cache\textureCache.cpp:5096` (caller
  `InvalidateCpuAliases`); the consumer `src\src\graphics\host_gpu\renderer\pipeline\descriptors.cpp:1548-1552`.
- Current behavior: `ImageGroupStands` skips re-checking a group's images only while the global epoch
  is unchanged:

  ```cpp
  const auto epoch = g_image_clean_epoch.load(std::memory_order_acquire);
  ...
  if (epoch_on && group.clean_epoch == epoch) { ... }   // memo hit
  ...
  : ImageGroupImagesClean(cache, prepared) ? GroupOutcome::Clean
  ```

  `InvalidateCpuWrite` bumps the epoch for a same-page write even when the write does not touch the
  image's own bytes, and `InvalidateCpuAliases` reaches it for every guest CPU write that hits a
  tracked image page. One unrelated write to a shared page therefore invalidates every group's memo.
- The change: keep the epoch, but bump it only when a write overlaps an image that is actually bound
  in some group (track a per-image "bound" flag set by PrepareBindings), or make the group memo depend
  on a per-image epoch list rather than the global counter. When the memo misses, `ImageGroupImagesClean`
  (descriptors.cpp:1484) already runs the exact check, so a miss costs only the loop over the group's
  images (IsTextureClean and IsColorClearCurrent per image). The saving is bounded by how often the
  memo misses for reasons other than real changes, which the existing
  `KYTY_DEBUG_IMAGE_EPOCH_STATS=1` output (counts state/epoch/off/clean/dirty and the top bump sites)
  already reports. Measure that first.
- Estimated saving: this is inside PrepareBindings::Images (0.2 us self, 2 calls per draw). The saving
  is the fraction of `clean` outcomes that a per-image epoch would turn into `epoch` hits. Unknown
  until the stats are read; likely small per draw if most group checks are already `epoch` hits.
- Correctness risk: medium. `IsTextureClean` and `IsColorClearCurrent` depend on state beyond the
  epoch (`KYTY_VERIFY_CLEAN_EPOCH=1` exists for this). Any new dependency must bump the new per-image
  counter.

### 4. Maybe-dirty image edges are hashed twice per CPU write event

- File: `src\src\graphics\host_gpu\renderer\cache\textureCache.cpp:938-940` (MarkAsMaybeDirty) and
  `:2770-2776` (RefreshImage); `src\src\graphics\host_gpu\renderer\image\image.cpp:1282-1299`
  (`HashGuestEdges`).
- Current behavior: a same-page CPU write sets `m_maybe_cpu_dirty` (image.h:272). The edge hash is taken
  when the image is marked (938-940) and again at refresh (2772-2776):

  ```cpp
  const auto hash = image.HashGuestEdges();
  if (image.NeedsMaybeCpuHash()) { image.SetMaybeCpuHash(hash); return; }
  (void)image.ResolveMaybeCpuHash(hash);
  ```

  `HashGuestEdges` XXH3-hashes up to 2 pages (8 KiB) through `TryReadBacking`.
- The change: take the baseline hash only once, at mark time, and at refresh compare against it without
  a second `SetMaybeCpuHash` round trip. That removes one of the two hashes per event but keeps the
  behavior. The correctness argument holds because only the edge bytes inside the image range can change
  the result (same-page writes that do not overlap the image range do not change image bytes). Do not drop
  the mark-time hash: it is the baseline before the write becomes visible to the refresh.
- Estimated saving: about one 8 KiB XXH3 (roughly 0.5-1 us) per maybe-dirty event. Frequency per frame is
  unknown; check with the image-epoch stats before doing it.
- Correctness risk: medium. The baseline must be read before any later write can change the edge bytes.

### 5. Buffer-set generation invalidates every cross-buffer entry on any create or delete

- File: `src\src\graphics\host_gpu\renderer\cache\bufferCache.cpp:324` (`m_buffer_set_generation++`);
  consumer `src\src\graphics\host_gpu\renderer\pipeline\descriptors.cpp:3211-3221`.
- Current behavior: any buffer creation or deletion bumps the set generation. On the next rebind each entry
  whose `buffer_set` differs runs `IsBufferAlive` (descriptors.cpp:3218-3220) and updates its stored
  generation. That is per entry, lazy, and cheap, so the cost is only one `IsBufferAlive` per entry after
  each churn event.
- The change: none recommended now. The lazy revalidation is already amortized. Revisit only if churn is
  high in fights (buffer-keep stats `not-found` / `no-record` counts would show it).
- Estimated saving: small.
- Correctness risk: n/a.

### 6. Per-call zeroing of shader_data and table block in RebindBuffers

- File: `src\src\graphics\host_gpu\renderer\pipeline\descriptors.cpp:3180-3181` (`std::fill` of the tail of
  `prepared.shader_data`) and `:3191` (`block.assign(layout.table_srt_dword, 0u)`).
- Current behavior: every call clears the memory-offset tail and, in table mode, reassigns the whole block,
  before `pack_memory_offset` ORs bits into it.
- The change: only write dwords that `pack_memory_offset` or the table writes will touch, or clear once per
  draw in the caller where the buffer is reused. Small, mechanical.
- Estimated saving: tens of nanoseconds per call at most; small relative to 0.38 us.
- Correctness risk: low, but any dword left unwritten must be proven zero from the previous draw.

## Already amortized (no action)

- `TouchBuffer` dedupes per GC tick (bufferCache.cpp:385).
- `TouchImage` dedupes per GC tick (textureCache.cpp:930-933).
- `RangeMapGeneration()` is one atomic read per RebindBuffers call (descriptors.cpp:3193).
- `IsRegionCpuCleanHint` is already the summary-word design (memoryTracker.h:98-131): a clean range costs one
  atomic per region. A per-region generation adds little over it.

## Recommended order

1. Finding 1 (split the miss counters, one replay). It decides whether any of the rest matters.
2. Finding 3 stats (`KYTY_DEBUG_IMAGE_EPOCH_STATS=1`) and finding 4 count, from the same replay.
3. Only then consider finding 2 (per-region generation) behind `KYTY_VERIFY_CROSS_BUFFER_CACHE`, with an
   in-game menu check before anything ships.
