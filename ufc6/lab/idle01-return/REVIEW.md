# idle-01 return (Gemini) - review, 2026-12-06

The return was pasted in chat (not saved as a file). `applied.diff` is what went into `src/` (backups `*.before-idle01` beside each file).

## Checked against code
- **Five `Buffer::Fill` call sites** (bufferCache.cpp 372 / 3215 / 3241 / 3268 / 3722): OK.
- **WRITE_DATA <= 64 dwords on GPU pages:** goes through `WriteBacked` / `OverwriteGpuBytes` -> `MirrorLabel` (graphicsRun.cpp ~885-890). With `KYTY_EOP_LABEL_MARKERS=0` that is one Fill (2 barriers) per dword: OK.
- **Source of the 180-fill burst after db391216:** that it is label mirrors of 64-dword WRITE_DATA is still a guess. `KYTY_DEBUG_FILL_SITES` tells (label count vs bytes).
- **Thread-count pass:** recorded on `buffer.Handle()`, which emits the compute-chain flush when the chain is pending (context.cpp `CommandBuffer::Handle`): OK.
- **WRONG: "`KYTY_CHAIN_IMAGE_SKIP` not set".** Play-perf.cmd:72 sets it, so item 6a is moot.

## Applied (all default off, in-run A/B through `_ab_off.flag`)
- **`KYTY_DEBUG_FILL_SITES=1`:** as returned (`NoteFillSite` as a static function before `Buffer::Fill`; `switches.h` include added).
- **`KYTY_FILL_BATCH=1`:** `QueueFill` / `FlushFillBatch` as returned, used only by `MirrorLabel`, and **flushed before `MirrorLabel` returns**.
  - This is the review fix. A batch never outlives the call, so no draw or image op (not covered by the returned flush points) can reorder ahead of queued fills.
  - Gain: one barrier pair per label write instead of one per dword. A 64-dword WRITE_DATA goes from 128 barriers to 2.
  - Batching across calls is not done; it would need the `commandBuffer.cpp` choke point Gemini asked for.
  - DMA and GDS fills keep `Buffer::Fill` (single fill per call, no gain).
  - The returned flush calls in DispatchDirect/Indirect, CopyBuffer, FlushUploadBatch and the pre-submit hook were left out: the queue is always empty outside `MirrorLabel`.
- **`KYTY_THREADCOUNT_MERGE=1`:** as returned.
  - Pass on `ChainHandle()` when `ComputeChainEnabled()`.
  - First barrier widened to read|write.
  - Second barrier: compute-shader read only when with_extent.
  - The dispatch's write-hazard barrier is skipped (covered by the widened barrier; `MarkChainFenced` is not called, which is conservative).
- **`KYTY_THREADCOUNT_CPU=1`:** as returned (CP `DispatchIndirect`). Args on a page not GPU-modified are read with `TryReadBacking` and sent to `DispatchDirect`.

## Not applied
- **`KYTY_EOP_LABEL_MARKERS` runtime switch:** Gemini itself rates it high risk (no visibility barrier before read-only dispatches like 1c70cedf), and `vulkanWindow.cpp` was not sent.
- **`KYTY_NARROW_HAZARD`:** uses APIs not checked yet (`CommandBuffer::ChainRange`, `TextureCache::PeekImage`, `ChainDeferred`, `bindings.gds`, `image_sources`) and needs a draw/rendering reset guard. It also only covers DispatchDirect fully. Next round, after the measured gain of the first batch.
- **Image-upload staging barrier narrowing, DCC `!consume`, merging the write-hazard + indirect-args barriers:** prose only, no diffs; small (~0.02-0.1 ms/f each).

## Gemini's own estimate
- 0.45-0.8 ms/f at game clock for everything, against the ~1.3 ms/f ceiling.
- The applied part targets about 0.25-0.35 ms/f (fills ~0.17, thread-count ~0.08-0.18).
