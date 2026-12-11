# 03 Threading and pipelining: what still runs serially on Thread_Gpu

Read-only research. No source edited, nothing built or run. Source root: `<repo>\src\src`.
Evidence: `lab\tracy-c43\zones_self.csv` (self time per zone, aggregated over all threads), `lab\HANDOFF.md`,
and the defaults in `common\emulatorConfig.h`. Line numbers are from the files as they are now.

## Framing

- The speculator is not the bottleneck. Its own notes say 865,644 of 900,000 draws (96%) were taken ready
  (`HANDOFF.md`, c51 replay), and going from 1 to 3 workers changed nothing. The GPU thread never waits on it:
  `Take` and `Release` are a CAS and a store (`drawSpeculator.cpp:173-239`).
- So the speed lever is the per-draw work Thread_Gpu still does after adoption. Summing the GPU-only self zones
  in the CSV (DrawIndex, RefreshShaders, PrepareBindings and its children, AcquireRenderTargets, CommitBindings,
  Draw::EmitAndRecord, SetGraphicsDynamicParams) gives about 2.4 s over 932,150 draws, roughly 2.6 us per draw.
  These zones run only on Thread_Gpu while `KYTY_CMD_SPLIT` is off (its default, see finding 7).
- CSV caveat: the zones are aggregated across threads. `ShaderGetStaticVertexInputInfo` (939,733 calls) is run
  by both the worker and the GPU thread, so it is not attributed here.

## Findings (ranked by expected gain)

### 1. Bindings and render-target setup are not speculated: about 1.05 us per draw on Thread_Gpu

Code, `renderDraw.cpp:5844-5850` (per-stage `PrepareBindings`), `renderDraw.cpp:5888` (`AcquireRenderTargets`),
`renderDraw.cpp:6279` (`CommitBindings`), `descriptors.cpp:2518-2535` (`PrepareBindings` resets and fills the
buffer sources of each program).

Measured self time (zones_self.csv):
- PrepareBindings 356.0 ms over 1,780,354 calls (200 ns each, about 1.9 per draw)
- AcquireRenderTargets 246.3 ms over 939,456 calls (262 ns)
- CommitBindings::RecordPlanned 158.9 ms
- RebindImages 98.5 ms
- RebindBuffers::Uploads 61.5 ms
- PrepareBindings::Samplers 47.6 ms and PrepareBindings::Bindless 14.9 ms
Total about 983 ms, roughly 1.05 us per draw.

Why it stays serial: the speculator covers shader programs only (`drawSpeculation.h:18-21`, `SpeculatedStage`).
Bindings call into `BufferCache` (`descriptors.cpp:2936`, `auto& cache = m_context.GetBufferCache();`), which
mutates cache state, so a worker cannot run it today.

What to move: the pure parts (slot-to-resource mapping from the snapshot, descriptor layout, sampler order,
push-data layout) can go to the worker, with the `ObtainBuffer`/`ObtainImage` lookups left on Thread_Gpu. Adoption
would then check the same inputs the shader adoption already checks (user data, shader base, read sets).

Expected gain: perhaps a quarter of the 1 us, about 250 ms of this capture. Estimate only; no measurement yet.
Difficulty: high. Risk: high, because descriptor and cache state must match exactly. Start with a Tracy split
of `PrepareBindings` into "pure" and "cache lookup" before any code change.

### 2. Per-frame full drain of the recording queue on the upscaler path

Code, `renderPssr.cpp:489-490`:
```
// External runtimes record straight into the VkCommandBuffer: flush deferred commands first.
DrainGpuThreadCommands();
```
Same call at `renderPssr.cpp:692`, `:766`, `:930` (after `buffer.EndRendering()`, the FSR create path) and `:996`.
`DrainGpuThreadCommands` (`commandHooks.cpp:1715-1717`) is `BeforeDirect()`, which waits in `Drain()`
(`commandHooks.cpp:574-590`) until the consumer has run every queued command, with an unbounded `_mm_pause` spin.

So on each upscaler frame, Thread_Gpu waits for the submit thread to catch up completely. Whether this is one
drain per frame or more depends on how often these paths run. Confirm with `KYTY_DEBUG_STREAM_STATS=1`, which prints
`drains/s` and `direct/s`.

What to change: drain only up to the last queued command that touches the upscaler's inputs and outputs (the
targeted `DrainUntil` idea from the lab notes), or have the external runtime record in stream order. Note that
`QueueSubmit` does not drain by default: `commandScheduler.cpp:1195-1197` drains only when `m_async_submit` is false,
and that defaults to true (`emulatorConfig.h:108`).

Expected gain: removes one full recorder catch-up per upscaled frame. The size depends on how long the consumer
lags at that point; measure before estimating.
Difficulty: medium. Risk: medium, because the external runtime's command order must hold.

### 3. Adoption checks still run on Thread_Gpu, and the fast path that skips them is off by default

Code, `pipelineCache.cpp:2450-2455`:
```
static bool RefreshFastEnabled() {
    static const bool enabled = [] {
        const char* text = KYTY_GETENV("KYTY_REFRESH_FAST");
        return text != nullptr && std::strcmp(text, "0") != 0;
```
This is on only when the variable is set to something other than "0", so the default is off. The second switch,
`pipelineCache.cpp:2760-2763` (`KYTY_REFRESH_ADOPT_FAST`), is also off by default. With both off, every draw
runs `SameGraphicsStageRegisters` and `ShaderMapVersion` on Thread_Gpu, and it runs the vertex-table re-read (via
`VertexTableReadsUnchanged`) whenever the speculation's reads are not current (`pipelineCache.cpp:2684-2692`).

Measured: `RefreshShaders` self 589.6 ms over 939,456 calls, 628 ns per draw. It is the largest GPU-only zone after
`DrawIndex`. Its exclusive time includes the un-zoned body of `GetGraphicsPrograms`, so the zone cannot say which
check costs what.

What to change, in order:
1. Add zones inside `GetGraphicsPrograms` (the unchanged check, the vertex-table check, the adoption) to see what
   the 628 ns is.
2. Time `KYTY_REFRESH_FAST=1` and `KYTY_REFRESH_ADOPT_FAST=1` in a replay. The lab may already have numbers;
   I did not find them in `HANDOFF.md`.
3. If the checks dominate, have the worker compute one 64-bit key over the stage registers and user data, and
   compare it once on Thread_Gpu.

Expected gain: up to about 0.3 to 0.4 us per draw (280 to 370 ms in this capture) if the checks are most of the 628 ns.
Difficulty: low to test, medium to make default. Risk: medium. The fast path skips the vertex-table re-read under
`reads_current`; the existing `VerifyRefreshFast` check and `KYTY_VERIFY_SPEC_READS` exist to catch a wrong skip.

### 4. Per-draw PipelineCache mutex on Thread_Gpu, and the dispatch-speculation regression it blocks

Code, `pipelineCache.cpp:2831` (slow path of `GetGraphicsPrograms`, after the fast return at 2828):
```
Common::LockGuard lock(m_mutex);
uint32_t          push_data_cursor =
```
and `pipelineCache.cpp:2955` (`GetGraphicsPipeline`, every draw):
```
Common::LockGuard lock(m_mutex);
auto&             ctx = command.GetRegisters();
```
Two uncontended locks per draw cost roughly 40 to 100 ns, and under contention much more. The lab reports that
`KYTY_SPECULATE_DISPATCHES=1` regressed `3.27 -> 3.41 us/draw` from `PipelineCache::m_mutex` contention with the
draw speculator. I could not confirm that in the code: `SpeculateGraphicsPrograms` (`pipelineCache.cpp:3289-3335`)
reads under `programs_mutex` in shared mode (`pipelineCache.cpp:1333`), not `m_mutex`. Whatever the path is, it
needs to be found before finding 5 can work.

What to change: give the per-draw lookups a lock-free fast path keyed on a table version counter, or split
`m_mutex` into a table lock and a compile lock.

Expected gain: 90 ms or more over 932,150 draws from the lock itself; more if the speculator contends.
Difficulty: medium. Risk: medium.

### 5. Direct-dispatch handling: the largest per-op self cost, and dispatch speculation is off

Code, `pm4Handlers.cpp:1338-1355` (`CpOpDispatchDirect`, the handler that calls `cp.DispatchDirect`, no
other zone). Speculation is gated in `pipelineCache.cpp:3338-3344`:
```
bool SpeculateDispatchesEnabled() noexcept {
    static const bool enabled = [] {
        const char* value = KYTY_GETENV("KYTY_SPECULATE_DISPATCHES");
        return value != nullptr && std::strcmp(value, "1") == 0;
```
Default off. The walk only speculates dispatches when `SpeculateDispatchesNow()` is true (`drawSpeculator.cpp:580-581`,
`graphicsRun.cpp:2454-2458`).

Measured: `CpOpDispatchDirect` self 373.6 ms over 196,918 dispatches, 1.90 us each, the highest per-op self
cost on Thread_Gpu. Its own zone does not split out the compute-program lookup, so that lookup is probably inside
the self time (the indirect path has a separate `DispatchIndirect::GetComputeProgram` zone, 40.9 ms).

What to change: fix finding 4's lock first, then turn on dispatch speculation and measure again.

Expected gain: up to about 374 ms; a realistic 40 to 60 percent of that.
Difficulty: medium. Risk: medium. The lab recorded the regression, so this needs a before/after A/B.

### 6. The worker replays every register write, so the walk is serial per worker (why 3 workers did not help)

Code, `drawSpeculator.cpp:452-464`, the register handlers run for every packet on every worker:
```
case Pm4::IT_SET_CONTEXT_REG:
case Pm4::IT_SET_SH_REG:
...
    const auto handled =
        g_cp_op_func[opcode](shadow, header & ~1u, packet + 1, remaining, total_dw) + 1;
```
and `drawSpeculator.cpp:589-591`, where workers split only the speculation step:
```
if (seq % m_workers != worker) {
    // Another worker's draw.
```
Each worker walks the whole stream and applies every register write to its own `shadow`. Only the speculation
of a draw is partitioned. The register replay is therefore duplicated on every worker, and each worker's
walk is sequential.

Caveat: the speculator is not on the critical path (finding framing), so the walk's cost matters only once
the GPU thread is waiting for it. Before changing anything, add zones that split the walk (register replay) from
the speculation, and check the worker's `missed` and `behind` counters (`KYTY_DEBUG_SPEC_STATS=1`).

What to change: one walker that produces a compact per-draw record (the registers the shader lookup reads, plus
the user data), and N workers that speculate from those records. Copying a whole `HW::Context` per draw would
be too costly; the record must hold only what the lookup reads.

Expected gain: unknown until the walk is measured. Difficulty: medium-high. Risk: medium, because the walker's
register state must match what the GPU thread sees.

### 7. The command split and the speculator are mutually exclusive; the lab's pipelined design is not in the source

Code, `graphicsRun.cpp:2235-2236` (`m_split_worker == nullptr && DrawSpeculator::Enabled()`) and
`graphicsRun.cpp:2455` (`m_split_worker == nullptr && m_speculator != nullptr && ...`). The split is opt-in
(`graphicsRun.cpp:94-101`, on only when `KYTY_CMD_SPLIT` is set to something other than "0"; the default is off).
The lab recorded `KYTY_CMD_SPLIT=1` at `-5.0 fps` (`HANDOFF` "do not turn on" list).

The lab's cloud-41 design (`KYTY_PIPELINED_COMMIT`, frontend resolves shaders, backend records, the speculator
stays on the frontend) is written up in a text note under `lab\gemini-return\` (the exact file was not identified;
a grep for the string `cloud41_pipelined_commit` finds it). A search of `src` for `PIPELINED_COMMIT` and
`PipelinedWriteRanges` found nothing, so it is a proposal only.

What to change: keep the speculator running with the split, so the frontend resolves each draw's programs from
the worker's result. That is the pipelining the lab describes.

Expected gain: the lab estimates 6.5 to 7 ms per frame on Arena B, but that is unmeasured, and the current split
is slower.
Difficulty: high. Risk: high. The lab's cloud-28 split drained about 320 times per frame, which is what made it slow.

### 8. Smaller waits on the GPU thread: snapshot copy under lock, and the precompile join

(a) `drawSpeculator.cpp:145-162`: `Restart` takes `m_mutex` on Thread_Gpu and copies the processor's `ctx`,
`ucfg`, `sh_ctx` and the stack into the snapshot. The worker copies the whole snapshot under the same lock at
`drawSpeculator.cpp:397-403`:
```
std::unique_lock lock(m_mutex);
...
*mine = *m_snapshot;
```
So a restart can wait behind a full struct copy. Fix: double-buffer the snapshot and swap an index under the lock.
Gain: small, and only per restart (count it with `KYTY_DEBUG_SPEC_STATS`). Difficulty: low. Risk: low.

(b) `pipelineCache.cpp:1910-1913`:
```
void PipelineCache::WaitForPrecompile() {
    if (m_precompile_done.load(std::memory_order_acquire)) return;
    std::lock_guard lock(m_precompile_join_mutex);
    if (m_precompile_thread.joinable()) m_precompile_thread.join();
```
Called on every `GetGraphicsPrograms` (`pipelineCache.cpp:2659`), on compute (`:2316`) and at `:2902`. While
the replay runs (`m_precompile_done` is set false at `:1898`), a draw joins the whole replay thread. This is a
startup cost, not a fight cost, but it explains the one-off outliers in the CSV (`PrepareBindings` max 210 ms,
`CommandProcessor::Process` max 8.17 s). Fix: wait only for the programs the draw needs.
Difficulty: medium. Risk: medium.

## Every blocking wait on the Thread_Gpu path

Confirmed on the default configuration (speculator on, split off, recording on, async submit on, async pipelines off):

| Where | What it waits on | When |
|---|---|---|
| `drawSpeculator.cpp:146` | `m_mutex` (Restart) | Each restart; contends with the worker's copy at `:397-403` |
| `commandHooks.cpp:440-447` | `WaitForSpace`, a yield loop | Only if the 64 MB ring is full |
| `commandHooks.cpp:551` | `t_stream->Drain()` in `Routed()` | A routed call from a thread that does not own the buffer |
| `commandHooks.cpp:556-560` | `BeforeDirect()`, a full drain | Every unhooked direct Vulkan call from a routing thread |
| `commandHooks.cpp:574-590` | `Drain()`, unbounded `_mm_pause` spin | Used by all of the above and by `DrainAll` |
| `commandHooks.cpp:564-570`, `:1557-1567` | `DrainAll()` | Pool calls: `vkAllocateCommandBuffers` (`commandScheduler.cpp:82`, `bindlessTable.cpp:431`) |
| `commandHooks.cpp:1585` | `stream->Drain()` in `FallbackHook` | Fallback calls on a routed buffer |
| `commandHooks.cpp:1715-1717` | `DrainGpuThreadCommands()` | `renderPssr.cpp:490, 692, 766, 930, 996` (finding 2) |
| `commandScheduler.cpp:1197` | `DrainGpuThreadCommands()` | Only when `m_async_submit` is false (off by default) |
| `pipelineCache.cpp:1910-1913` | `m_precompile_join_mutex` and `join()` | Every draw during the replay (finding 8b) |
| `pipelineCache.cpp:2146` | `m_context_ready_future.wait()` | Compute replay, reached from the lookahead on Thread_Gpu (`graphicsRun.cpp:2295, 2535, 2542`) |
| `pipelineCache.cpp:1000-1030` | Inline program compile (`ProgramWait::Wait`) | Each draw whose program is missing. Default `ProgramWait::Wait` because `async_pipelines_enabled = false` (`emulatorConfig.h:114`); I did not trace the compile call itself |
| `pipelineCache.cpp:2831`, `:2955` | `m_mutex` (`LockGuard`) | Every draw (finding 4) |
| `pipelineCache.cpp:1201`, `:1214` | `programs_mutex` unique | Owner thread not identified |

Opt-in only (off by default), listed for completeness:
- `graphicsRun.cpp:213-227` `CmdSplitWorker::Acquire`, `:260-280` `Drain`, `:313` `m_head.wait`
- `pipelineCache.cpp:1936` `fut.wait()`, only with `KYTY_PRECOMPILE_WAIT_COMPUTE=1`
- `graphicsRun.cpp:1643` `sleep_for(1 ms)` in `HoldForCapture`, capture only
- `renderDraw.cpp:840-874` `DrawRepeat::mutex`, only with `KYTY_DEBUG_DRAW_REPEAT`

Not read (no conclusion): `descriptors.cpp:613-623` and `:2708-2713` (static mutexes, the second may be on the
bindings path), `renderDraw.cpp:1128-1132`, `:4928-4930`, `:6056-6062` (static mutexes),
`pipelineCache.cpp:369-371`, `graphicsRun.cpp:697` and `:1132-1141`, `shaders.cpp:1481-1489` (thread unknown).
I found no `vkWaitForFences` or `vkQueueWaitIdle` in `renderDraw.cpp`, `graphicsRun.cpp` or the pipeline directory;
the scheduler's fence and semaphore waits were not checked.

## Things to measure first

1. Spin time. The recorder's `Drain` spin (`commandHooks.cpp:574-590`) and `WaitForSpace` (`:440-447`) burn CPU
   on the thread that waits. If "Thread_Gpu 98% busy" is measured as thread CPU time, part of it is spin, not work.
   Time these spins before acting on findings 2 and 5. `KYTY_DEBUG_STREAM_STATS=1` prints `drains/s` and `direct/s`.
2. A zone split of `GetGraphicsPrograms` (finding 3) and `PrepareBindings` (finding 1).
3. Worker split of walk and speculation (finding 6), so the 3-worker result can be explained.

Limits: no build, no run, and no edits. The CSV is not split by thread. The lab's numbers are taken as reported.
