# 04: PM4 overhead and skipped work (Thread_Gpu, read-only research)

Scope: src\src\graphics\guest_gpu (command_processor, graphicsRun.cpp, hardwareContext.h) and the
draw entry in src\src\graphics\host_gpu\renderer\renderDraw.cpp. No source, build or process was
touched. Read sources: as of this check, the working tree.

Per-frame numbers below divide the Tracy CSV (lab\tracy-c43\zones_self.csv) total_ns by 240 frames
(CpOpFlip count = 240). Tracy zones are inclusive/self as the CSV names them; treat them as
approximate.

## Ranked findings

### 1. Draw memo and draw template: REJECTED for draw memo (correction added after the report was first sent)

Correction: `lab\HANDOFF-archive-to-20261209.md:337` records an A/B of `drawmemo` (12-06, log 183821): 96.6% hit
rate, but gpu-gap +1.79 ms/f (-2.64 fps). Verdict: REJECT, keep OFF. Also `HANDOFF-archive-to-20261209.md:699`
lists `KYTY_DRAW_MEMO=1` among confirmed OFF/regressed switches. Do not retest draw memo. The draw template
(`KYTY_DRAW_TEMPLATE`) has no recorded result in the lab notes; it still needs KYTY_DESCRIPTOR_BUFFER=1.

Original text follows (its test recommendation is superseded by the rejection above):
- `src\src\graphics\host_gpu\renderer\renderDraw.cpp:2145-2151` (DrawMemoEnabled, `KYTY_DRAW_MEMO=1`)
- `src\src\graphics\host_gpu\renderer\renderDraw.cpp:2955-2961` (DrawTemplateSwitchEnabled, `KYTY_DRAW_TEMPLATE`)
- `src\src\graphics\host_gpu\renderer\pipeline\descriptors.cpp:3941` (RecordMemoStage) and `:3826` (ReuseMemoImages)
- Play-c30 sets them only for words: `run-c28\Play-c30.cmd:233` (drawmemo), `:304` (tmpl, which also needs KYTY_DESCRIPTOR_BUFFER=1).

Code (renderDraw.cpp:2145):
```
static bool DrawMemoEnabled() {
    static const bool enabled = [] {
        const char* text = KYTY_GETENV("KYTY_DRAW_MEMO");
        return text != nullptr && std::strcmp(text, "1") == 0;
```
The engine already keys draws on the context content hash and has a recorded-binding path for them.
Per-frame cost of what a hit would skip (CSV total_ns / 240): RebindBuffers 2.80 ms (1.78M calls, about
7.4 per draw), PrepareBindings 1.48 ms, CommitBindings 0.68 ms, RefreshShaders 2.46 ms.

Change: no code change to try it first. A/B `drawmemo` and `tmpl` on a replay with `KYTY_VERIFY_DRAW_MEMO=1`
(Play-c30 word `drawmemoverify`). The lab memory log (`memory\ufc6.md`) says DRAW_MEMO "binds buffers by
remembered id without a page-table check" and is unsafe. Fix that check before any fight test.

Estimated saving: up to 2-4 ms/frame on Thread_Gpu if hit rate is high. Not measured.
Risk: HIGH. Wrong bindings are silent. Memo was marked unsafe. Verify mode exists, so use it.

### 2. Draw chain is invalidated by redundant context writes (content-hash mode is off in the test config)
- `src\src\graphics\host_gpu\renderer\renderDraw.cpp:1988-2004` (ChainContentHashEnabled, ContextUnchanged)
- `src\src\graphics\guest_gpu\hardwareContext.h:681` (`g_context_register_writes`, thread_local counter)
- `src\src\graphics\guest_gpu\command_processor\pm4Handlers.cpp:2549` (`HW::g_context_register_writes++;` in CpOpSetContextReg)
- `src\src\graphics\guest_gpu\command_processor\pm4Handlers.cpp:2070` (same, in CpOpIndirectCxRegs)

Code (renderDraw.cpp:2001):
```
static bool ContextUnchanged(uint64_t writes, uint64_t hash, uint64_t current_hash) {
    return writes == ActiveCxWrites() ||
           (ChainContentHashEnabled() && hash == current_hash);
}
```
The counter moves on every SET_CONTEXT_REG packet, even when the value is the same. The content hash
(`hardwareContext.h:987-1003`, NoteRawWrite) already ignores unchanged values. With `KYTY_CHAIN_CONTENT_HASH`
unset (Play-c30 does not set it; only `KYTY_DYNAMIC_STATE_CHAIN=1` at Play-c30.cmd:151), a chain breaks on
rewrites of the same values.

Change: first A/B `KYTY_CHAIN_CONTENT_HASH=1` (with `KYTY_VERIFY_DRAW_CHAIN=1` for the check). If it holds,
consider it for the test config. Do not change the counter's meaning: the split worker also reads it
(graphicsRun.cpp:2944, 2946 NeedsContextSend).

Estimated saving: chain-miss work avoided, maybe 0.3-1 ms/frame. Unmeasured. Use the chain-refused stat
line (KYTY_DEBUG_DRAW_PHASES) to see how many misses are due to context writes.
Risk: MEDIUM. Hash covers context registers only; the chain also relies on cx_hash and ucfg state.

### 3. Empty draws (index_count or instance_count 0) do everything before the early return
- `src\src\graphics\host_gpu\renderer\renderDraw.cpp:6783-6806` (RenderExecutor::DrawIndex)
- `src\src\graphics\host_gpu\renderer\renderDraw.cpp:6966-6977` (DrawIndexAuto, same order)
- `src\src\graphics\guest_gpu\graphicsRun.cpp:2932-2960` (CommandProcessor::DrawIndex, no zero check; split-worker path enqueues empty draws at 2941-2958)

Code (renderDraw.cpp:6795-6806):
```
auto& ucfg   = buffer.GetUserConfig();
...
buffer.SetDebugInfo(...);
Common::LockGuard lock(m_context.GetMutex());
if (args.index_count == 0 || args.instance_count == 0) {
    g_pm4_ops.outcome = Pm4OpTimer::Empty;
    return;
}
```
Before the check, each draw runs StampGpuWrites (6784), PopPendingOperations (6793), SetDebugInfo (6798) and
takes the context mutex (6802). In split mode the empty draw is also copied into a worker slot
(graphicsRun.cpp:2942-2957).

Change: move the zero check into CommandProcessor::DrawIndex after `NumInstances()` (graphicsRun.cpp:2934-2936)
and into CpOpDrawIndexAuto's path, so empty draws never reach the renderer or the split worker. Keep
PopPendingOperations if it has ordering effects (check first). Count the share first with the existing
`outcome_counts[kind][Empty]` (host_gpu\renderer\debug.h:337, 352, printed under KYTY_DEBUG_DRAW_PHASES).

Estimated saving: 0 to about 0.3 ms/frame, depends on empty share (unknown).
Risk: LOW-MEDIUM. The only behavior to keep is the pending-operation pop order.

### 4. Register writes run the setter even when the value did not change
- `src\src\graphics\guest_gpu\command_processor\pm4Handlers.cpp:2547-2555` (CpOpSetContextReg)
- `src\src\graphics\guest_gpu\command_processor\pm4Handlers.cpp:2604-2639` (CpOpSetShaderReg)
- `src\src\graphics\guest_gpu\command_processor\pm4Handlers.cpp:1014-1025` (HwShSetRegisters: two indirections per dword)
- `src\src\graphics\guest_gpu\hardwareContext.h:987-1003` (NoteRawWrite returns void; the caller cannot skip the setter)

Code (pm4Handlers.cpp:2553, 2573):
```
for (uint32_t i = 0; i + 2u < KYTY_PM4_LEN(cmd_id); i++) {
    cp.GetCtx().NoteRawWrite(cmd_offset + i, buffer[1 + i]);
}
...
auto pfunc = g_hw_ctx_func[cmd_offset & (Pm4::CX_NUM - 1)];
```
CSV totals per frame: SET_SH_REG (CpOpSetShaderReg) 57.5k calls, 0.83 ms; INDIRECT_CX 4.9k calls, 0.96 ms;
INDIRECT_SH 4.0k calls, 0.29 ms. Handler path is about 14-200 ns per packet in this build (see caveat).

Change: NoteRawWrite returns "changed". Skip the setter only for pure-store handlers, where the same value
gives the same state (not HwShSetPsUserSgpr, which also writes the user-data marker,
pm4Handlers.cpp:1137-1150). Start with CpOpIndirectCxRegs (pm4Handlers.cpp:2093-2101, the pure-store case).

Estimated saving: about 0.3-0.6 ms/frame (about 1-2% of Thread_Gpu). Unmeasured.
Risk: MEDIUM. Some setters set dirty flags or depend on order. Each handler must be checked first.

### 5. Per-packet bookkeeping in ProcessPm4
- `src\src\graphics\guest_gpu\graphicsRun.cpp:2350-2352` (`g_gpu_state->ProcessCommands()` every packet)
- `src\src\graphics\guest_gpu\graphicsRun.cpp:2366` (`RecordRecentPm4(packet, remaining_dw);` every packet; static gate inside)
- `src\src\graphics\guest_gpu\graphicsRun.cpp:2449-2452` and `:2538-2539` (4 atomic loads of pipeline counters per draw)
- `src\src\graphics\guest_gpu\graphicsRun.cpp:2326-2342` (IsDrawOpcode/IsDispatchOpcode switch, called up to 3x per packet)

Code (graphicsRun.cpp:2350):
```
if (g_gpu_state != nullptr) {
    g_gpu_state->ProcessCommands();
}
```
ProcessCommands is one acquire load when the queue is empty (graphicsRun.cpp:731-733). Packet dispatch itself is
already a table, not a switch or std::function (pm4Dispatch.cpp:245-251, constinit tables), so there is no
table change to make.

Change: read `m_pending_commands` inline before the call; compute `draw` and `dispatch` once per packet
(256-entry bool table); read the pipeline counters once per draw; gate RecordRecentPm4 at the call site.

Estimated saving: about 0.1-0.3 ms/frame (about 80k packets per frame, a few ns each). Small.
Risk: LOW.

### 6. Tracy build inflates the per-packet numbers (measurement, not a code fix)
- `src\src\common\profiler.h:45-56` (KYTY_PROFILER_FUNCTION/BLOCK are a ScopedZone per handler)
- Handlers with a zone: pm4Handlers.cpp:1339 (DispatchDirect), 2069 (IndirectCxRegs), 2549 (SetContextReg), 2605 (SetShaderReg).
- `src\3rdparty\tracy\CMakeLists.txt:111` (TRACY_ENABLE defaults OFF). The tracy-c43 build must have it ON, which is why the zones exist in the CSV. Verify in its CMake cache.

Effect: the CP handler means in zones_self.csv (SET_SH_REG 14 ns, INDIRECT_CX 197 ns) include zone overhead.
A normal build pays much less. Do not size the packet-decode work from those numbers. There is also no
CpOpSetContextReg row in the CSV, so context-register cost is not measured directly.

Estimated saving: none in the game; it changes the target ranking (per-draw renderer work, RebindBuffers 2.8 ms,
RefreshShaders 2.5 ms, DrawIndex 2.6 ms per frame, outranks packet decode).
Risk: none.

## Checked and ruled out (do not repeat)

- Packet dispatch: table-driven (pm4Dispatch.cpp:11-251). No switch, no std::function.
- Env and config lookups in hot paths: all in static caches (renderDraw.cpp:2145, 2955, 4421-4426, 6340-6341, 6752;
  descriptors.cpp:2601-2611, 2766-2770, 2822-2828). Config::GraphicsDebugDumpEnabled is a pointer read (emulatorConfig.cpp:178-184).
- FileSwitch::Exists (debug.cpp:997-1016) is time-throttled to 100 ms. With no OFF_FILE it returns at once.
  Play-c30 sets OFF_FILE only in A/B words, so this costs nothing in the default test config.
- LOG/printf in hot paths: all behind static flags (graphicsRun.cpp:2376, 2384, 2402-2423).
- Predication and per-op stats: behind env statics (graphicsRun.cpp:2384).
- Zero-size dispatches: already skipped before translation (graphicsRun.cpp:2768-2770).
- Draw speculation: already off-thread; Enabled() is cached (drawSpeculator.cpp:122-128).
- Threaded command recording: already on (record_thread_enabled), per lab\HANDOFF.md 2026-12-11.

## Notes

- Ranked by expected saving times confidence. Items 1 and 2 are the two that can be tested without code
  changes (env switches). Items 3-5 need source edits and a rebuild, which were not done here.
- Nothing was built, started, stopped or edited. The only file written is this report.
