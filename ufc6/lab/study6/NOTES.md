# study6: async compute queue (KYTY_ASYNC_QUEUE), study tree <repo>-study3

Status 2026-12-05: code done in study3; study build compiles and links
(<repo>-study3\build\kyty_emulator.exe, 23:42, no new warnings). Not run.

Build notes: build-study3-offline.cmd here = lab\build-study.cmd for study3 plus
FETCHCONTENT_FULLY_DISCONNECTED=ON and FFMPEG_PREBUILT_DIR=study2's ffmpeg-local (the plain
script tried to download FFmpeg and failed). Copied the missing 3rdparty\xxHash\build folder
into study3\src from study2 (identical to main). NOTE: the first (online) configure of the fresh
study3\build git-cloned the FetchContent deps (opus, xbyak, zydis, zstd, zarchive, ~140 MB in
study3\build\_deps) from GitHub, an unintended download; nothing else was fetched.

## Switches
- `KYTY_ASYNC_QUEUE=1` (default off): device gets two extra queues (compute-only family if it has 2
  free queues: the 3090's family 2; else graphics-family queues 1 and 2). Printed at start:
  `async queue: family N (...)` and `async queue: on (family N)`.
- `KYTY_ASYNC_QUEUE_SHADERS=<hex prefixes, comma>`: which dispatches may go there. Default `11699e14`
  (cloth). Token `ring` = every dispatch of a guest async compute ring.
  Nsight candidates (main, trace 232025): 11699e14b6c65766, 2ef93a49dbbed099, 9030fc64062e3620,
  db3e5243148cb940, 4822922f1413abae, 0c7e4ec4e387a0fa, 7e80065d6f78525b, 693dedc2d8b2028f.
- A/B: `KYTY_DEBUG_AB=asyncqueue` (off windows: no new async dispatches; joins still work).
- Needs async submit + deferred recording (both default on); else prints "off" and does nothing.

## Design
- One open command buffer at a time. For a listed, eligible DispatchDirect: everything its
  preparation records (uploads, copies, transitions) stays in the graphics buffer; that buffer is
  submitted as a *part* (tick stays open), the bindings + dispatch record into a buffer from an
  async-family pool, submitted as a part to the async queue, then graphics recording continues in a
  new buffer of the same tick.
- Sync (SubmitToQueues, submit thread, in order): two private timelines (gfx, async).
  - async buffer: waits gfx >= every graphics buffer submitted before it -> sees all earlier work.
  - graphics buffer: waits async >= m_gfx_wait_async (0 until a join; monotone afterwards).
  - last buffer of a tick: then an empty submit on join_queue waits gfx and async (latest values)
    and signals the master tick. So "tick T done" still = all work recorded up to T done on both
    queues: CPU waits, deferred ops, readbacks (readback queue waits master), pool/buffer reuse,
    labels/EOP/interrupt paths keyed by ticks need no change.
- Joins (graphics waits for all async submitted so far), recording thread:
  - CommitBindings: a draw/dispatch binding a buffer range an outstanding async dispatch writes, or
    writing (per program info) a range it reads; any program reading by address (DMA, bindless,
    has_address_writes, table mode, GPU-selected V#) joins outright.
  - Command hooks (ObserveThunk): copies (src read / dst write), fills, buffer<->image copies (buffer
    side from offset to end), vertex/index/indirect-arg buffers, push-descriptor buffers of helper
    passes; any command the hooks cannot decode (FallbackHook) joins; image-only commands ignored.
    Commands from another thread into the graphics buffer -> join at its submit.
  - Every guest WAIT_REG_MEM (backstop for guest cross-queue sync).
  - More than 1024 tracked ranges -> join.
- Eligibility (else counted as `refused reason:hash`): no images, no DMA/bindless/address writes/
  table mode, all buffers host-placed (no indirect roots), no GDS, no shared LDS spill buffer, no
  KYTY_GPU_DIRTY_TRACK entries for this dispatch (bitmap writes are by address), no full barriers.
- Buffers are created CONCURRENT across graphics/readback/async families (ShareBuffer, 3 families).
- Anything unexpected recorded into an async buffer (not a binding) is counted (`unexpected=`) and
  logged (first 8); it cannot move queues (other family).

## Files (study3/src/src/graphics/...)
- presentation/window/vulkanWindow.cpp: async + join queues (compute-only family preferred),
  shared families list.
- host_gpu/graphicContext.h: async_family/async_queue/join_queue, 3-family ShareBuffer.
- host_gpu/renderer/commandScheduler.{h,cpp}: parts, async pool, timelines, join queue, JoinAsync,
  AsyncCheck, observer, stats; zone-chunk guard for many buffers in one tick.
- host_gpu/renderer/commandHooks.{h,cpp}: AsyncUse observer calls in the recording hooks.
- host_gpu/renderer/renderCompute.cpp: list + eligibility, slice around bindings+dispatch.
- host_gpu/renderer/pipeline/descriptors.cpp: binding check in CommitBindings.
- host_gpu/renderer/renderContext.cpp: EnableAsyncQueue.
- guest_gpu/graphicsRun.cpp: join at WAIT_REG_MEM.
- drainStats.h, ShaderRecompiler.cpp: back to main's versions (earlier session leftovers / main newer).

## Stats line (every 5 s, only while listed dispatches occur)
`async-queue: parts=N joins <reason>=n ... refused <reason>:<hash8>=n ... unexpected=n`
parts = async buffers in the window (2 per frame for the cloth at ~45 fps -> ~450).
Joins by reason tell what limits overlap: binding / command-read / command-write / helper-binding /
other-command / by-address / wait-reg-mem / other-thread / range-cap.

## Risks / what to watch
- Device lost or hang: would mean a sync bug (check the log for vkQueueSubmit failures).
- Cloth flicker/stale/exploding cloth: a dependency the joins miss.
- No fps change with few joins: driver may serialize; Nsight shows whether the async queue overlaps.
- gpu-busy/gpu-gap and zone numbers are per buffer and assume one queue: with overlap they are
  approximate (union in tick order). Use fps + Nsight for the verdict.
- Not covered: DispatchIndirect, images, async-ring routing beyond the `ring` token (per-dispatch
  slices: 2 extra submits each, maybe costly for ~66 ring dispatches a frame).
