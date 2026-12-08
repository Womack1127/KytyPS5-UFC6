# cloud-25 (frame capture + replay): what we took, what we changed (2026-12-07)

## Applied: capture only (`KYTY_FRAME_CAPTURE`, word `capture`, `run\Record-capture.cmd`)
Files: `src/src/graphics/frameCapture.{h,cpp}`, `frameCaptureFormat.h` (new, in `graphics/` so the
existing source glob picks them up). Hooks: renderContext.{h,cpp}, graphicsRun.cpp, agc.cpp,
videoOut.cpp, memory.{h,cpp}, performanceOverlay.cpp. Backups: `before/`. No shader/pipeline file
touched (no shader cache rebuild).

Changes against Gemini's diff, and why:
1. **Write watches go through the PageManager** (one more write watcher per page) instead of
   `ProtectPreservingExecute` on every page. Gemini's version overrode the buffer cache's own
   protections: the end-of-capture "ReadWrite on everything" would have dropped every cache watch
   (stale GPU data after a capture), and re-protecting to Read could expose GPU-dirty (NoAccess) pages.
2. **Only GPU-visible memory** (RenderContext mapped ranges) is watched and snapshotted: CPU-only memory
   never reaches the GPU, so a replay does not need it. Smaller snapshot, fewer faults.
3. **Host writes** (file reads into guest memory call `InvalidateMemory` first) lift the capture watch
   too; a ReadFile into a read-only page would fail instead of faulting.
4. **Watch first, then read** at each flush (Gemini read first, losing writes between read and watch).
   One mutex covers "dirty -> watched" and the fault check, so a fault never removes a watcher that
   was not added yet.
5. **Frame boundary from the flip packet** (`AgcDcbSetFlip` marks it, the next graphics submission ends
   the frame). UFC 6 flips from the command buffer, so `VideoOutSubmitFlip` alone may never fire. CPU
   flips are still recorded (source=Cpu) for titles that use them.
6. **No LabelWait events.** Gemini hooked `CommandProcessor::WaitRegMem`, which is the GPU's own wait on
   Thread_Gpu, not a game-thread wait; a replay waiting on the CPU there could deadlock until timeouts.
   Instead every event carries `gpu_progress` (command-processor label/EOP writes so far); a replay
   waits for the same count before applying the event, which keeps game writes from overtaking GPU
   work the game had waited for.
7. **eop.bin** logs every label/EOP write (address, size, value) instead of a per-frame hash, so a
   replay can report exactly where it drifts.
8. Capture goes into `<dir>\<date_time>\` (one folder per capture, never outside the given dir).

Known limits: GPU-only data written before the capture started (not downloaded) is stale in the
snapshot; render targets/history start empty in a replay (first frames differ). GPU-thread CP writes
(WRITE_DATA) to watched pages are stored as page contents. Reads of GPU memory that do not fault
(kernel paths that download directly) are not logged as readback events yet.

## Not applied yet: replay (`--frame-replay`), replaycmp.py
Gemini's replay boots RenderContext/VideoOut by hand and calls functions that do not exist
(`Presenter::PresentOffscreen`, `ReadLastPresentedRgba8`, a `RenderContext(Window*)` constructor). Our
RenderContext is made by the window (vulkanWindow.cpp) after `Init()`. Plan: a `--frame-replay` path in
`emulator.cpp` Run() that does the normal Init + window, then a replay thread instead of LoadElf/Execute:
VideoOutOpen + RegisterBuffers2 from the manifest, map the recorded ranges (allocate direct memory at the
same physical offsets), write the snapshot, then feed events (waiting on gpu_progress). Needs a capture
to develop against, and running kyty_emulator in replay mode (the user's OK).

Tool: `lab/replay/capinfo.py <capture dir>` checks a capture offline (no emulator).
