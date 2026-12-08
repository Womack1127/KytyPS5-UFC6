# Shader study notes

## Status
- Started 2026-12-05 13:51. `kyty_emulator-merge.exe` was running, so no copy, build or bench yet (hard rules 1-3). Read-only analysis only.
- TODO once the game is closed: `robocopy <repo>\src <repo>-study\src /E /XD build`, then `lab\build-study.cmd`.

## 0df40019 static look (lab\base_0df40019\spv_0df40019f205c72d_r1002.spvasm, 3957 lines)
Top opcode counts:
- OpBitcast 588, OpExtInst 304, OpSelect 287, OpIAdd 285
- OpAccessChain 256, OpShiftRightLogical 241, OpBitwiseAnd 166, OpLoad 154
- OpArrayLength 106 (one per buffer access: not hoisted), OpULessThan 104 (bounds checks)
- OpGroupNonUniformBallot 80 (wave64 projection / exec-mask handling)

Hypotheses to test in the lab:
1. Hoist or CSE OpArrayLength. It is re-evaluated per access (106 of them).
2. Many bounds-check ULessThan + Select pairs. Check whether they can be proved redundant, or merged per base address.
3. 80 ballots: check which are exec-mask maintenance that is never consumed.
4. 588 Bitcasts: probably free, but they can block spirv-opt CSE.

## Update 13:58: read FROM_MAIN.md
- Study build OK (kyty-ufc6-study\build). Needed an extra copy of 3rdparty\xxHash\build (robocopy /XD build skipped it).
- Retracted: the ArrayLength, bounds-check, ballot and bitcast hypotheses above. The main session says they are done, free, or CSE'd by the driver.
- `lab\base_0df40019` is from the OLD translator. Regenerate with the study build (`--out`).
- Next, on the current base: measure the register cost of (a) projection lane pairs, (b) exec-mask OpSelects (~195), (c) per-thread scalars.
- Blocked: the game is running, so no bench yet. Baseline bench to `study\base_all.txt` as soon as it exits.

## 14:06 Baseline and first findings

**Baseline** (study build, game switches incl. split-wave list): `study\base_all.txt` (UTF-16; `base_all.u8.txt` is the UTF-8 copy).
- 655/655 validated shaders are `val=ok`; 4 were "skipped by replay checks".
- Compared with `results\all_cmp3.txt` (hash-keyed, `study\cmp_hash.py`): code +0.08%. 37eda09a is 168→96 regs and 5429ea1e is 255→168 because this run enables split-wave. Everything else is the same.
- 0df40019f205c72d: 106 regs, 24448 B, 3697 insts, 183 selects. Dump in `study\base_cur\`.
- NOTE: in the bench output the `driver-stats` line comes BEFORE its record line. My first parsers got this wrong.

**0df40019 structure** (current SPIR-V, 8x8x1 threads):
1. Setup: ImageFetch x4, then an outer `while` loop (%40).
2. Inside it: a ~660-line block (%45, lines 1803-2466) computes per-lane coordinates and depth.
3. Nested loops %46 / %49. The inner loop does 2 `ImageDrefGather`s on image_24 (a shadow map), 2 lane halves each. It has 8 consecutive scalar dword loads per iteration, `buffers[0][(iter*4+68..75) + (v81>>2)]`, followed by Fma chains.
4. Loop test: `ballot(!c)==ballot(true)` is an OpGroupNonUniformAll.
5. Post-processing selects/ifs (lines 3085-3636), then ImageWrites.

**Finding A:** the 8 per-iteration loads are STORAGE loads with a loop-variant address. `UniformViewRead` (BindingLayout.cpp:62) only accepts immediate offsets, so b0 never gets a uniform view. Wave-uniform loads cost one LSU op per host thread each.

**Finding B (probe pending):** the 8 addresses are `4*iter + {68..75} + (v81>>2)`. The only part not provably 16-byte aligned is `v81>>2`, so the driver may not merge them into 2 LDG.128. `exp\align16.py` rewrites `v81>>2` to `(v81>>4)<<2`. This is a measurement probe only, not semantically valid. If registers or size drop, the engine could emit one vec4 load per aligned 16 B group for `s_buffer_load_dwordx4/x8`. The V# base is aligned and the dwordx8 offset is an SGPR multiple of 4, so alignment can be proved in the frontend.
- Run: `lab\study\run3.ps1 base -` then `lab\study\run3.ps1 align16 exp\align16.py`.
- Blocked: the game was running again at 14:05.

**Not waste:** `Select %1557/%1558` (20 of 207) are `v >= FLT_MIN` denormal-flush compares, i.e. real `v_cndmask`s. NoContraction on FMul/FAdd matches PS5's unfused semantics.

## 14:10 Split-wave audit (priority request in FROM_MAIN.md), source review only

Game was running, so no dumps yet. Reviewed `spirvEmitterHelpers.cpp` (exchange), `spirvEmitterFlow.cpp`, `spirvEmitterProgram.cpp` (Ballot, loop guard), `SpirvEmitter.cpp` and `spirvEmitterAnalysis.cpp` (SplitWaveLocalInstructions).

**Exchange primitives look correct.** `ExchangeWaveValue` and `ExchangeWaveBallot` do store to slot[parity][me], then a Workgroup barrier (acq_rel, workgroup memory), then load. The parity is toggled in a per-invocation private variable. Two exchanges in flight cannot collide: a half cannot reach barrier N+1 until the other half has finished its loads for exchange N. This is sound as long as both halves execute the same number of exchanges in the same order.

**Suspect H1 (most likely): "local branches" (`KYTY_WAVE64_LOCAL_BRANCHES`, default ON).**
- `ConditionRef` in `wave_local_insts` makes each half branch on its OWN 32 lanes via `EmitHostBallotWord` (a Subgroup-scope vote). The comment justifies it as "a half whose lanes are all inactive skips code the guest ran with them masked, which only changes what the guest's compiler already treats as undefined".
- That holds for VECTOR results only. SALU work in the skipped region (loop counters, scalar accumulators, SGPR address math, s_mov of exec-derived values) is NOT undefined in the guest. The guest runs it whenever the whole wave takes the path. The analysis keeps a branch whole-wave only if a controlled block contains a barrier (`sync_blocks`) or a ReadFirstLane waterfall.
- If one half skips and the other doesn't, scalar SSA values merged after the region (non-U1 Phis, SGPR copies) differ between the halves. Code after the region then reads a stale scalar in one half only: wrong address, wrong counter, or wrong flag, for lanes 0-31 or 32-63 only. That fits a localized artefact (a black spike from the referee's head) that depends on which lanes are active, and that code changes only expose.
- The only protection is the ReadFirstLane exclusion and the "block syncs" rule. `Program::scalar_writes` (pc, reg) exists but `ResourceTracking` moves it out, so the emitter cannot see which blocks write scalars.
- **Cheapest A/B, no code change:** run the same fight with `KYTY_WAVE64_WARPS=1 KYTY_WAVE64_WARPS_ONLY=...` plus `KYTY_WAVE64_LOCAL_BRANCHES=0`. If the spike disappears, H1 is confirmed. The cost is the fps gained from local branches, which can be measured separately.

**Suspect H2 (hang/crash side): barrier pairing under NVIDIA semantics.** Every barrier is a Workgroup-scope `OpControlBarrier` (exec scope Workgroup). On NVIDIA, exited threads count as arrived. A barrier in lane-divergent code can pair partial warps. The emitter guards this with the `sync_blocks`/`whole` fixpoint, which assumes `current_block` is correct for every `NoteWaveSync`. Needs a dump-level check (below).

**Planned dump-level checker** (script to write once I can dump 5429ea1e / 37eda09a with `--out`):
1. List every `OpControlBarrier` (Workgroup exec scope) and the chain of branch conditions controlling its block.
2. Flag a controlling condition if it traces back to a Subgroup-scope vote/ballot without passing through the exchange load (a half-local condition). Flag it also if it depends on LocalInvocationIndex or SubgroupLocalInvocationId.
3. Compare the number and order of exchanges along each path.
4. For each local (`EmitHostBallotWord`) branch, list the Phis at its merge point whose incoming values differ and which feed later whole-wave code. Those are the scalar-divergence candidates for H1.

**Proposed fix for H1 (needs the dumps to confirm):** in `SplitWaveLocalInstructions`, mark a branch non-local when a controlled block (control[block] has it) writes scalar state that outlives the region. That needs a per-block "writes SGPR" bit, so the translator must keep `scalar_writes` mapped to blocks (pc to block). Alternative: make the merge-point scalar Phis explicitly exchange (one ballot-word vote plus a select from the active half), but that adds barriers.

## 14:14 RESULTS

### 0df40019 alignment probe: DEAD END
`exp\align16.py` (forces `v81>>2` to 16-byte alignment; 51 edits): 106 regs / 24448 B → 106 regs / 24320 B (-0.5%). The driver gains nothing from provable alignment, so vec4-grouping scalar loads is not worth doing. Finding B is dropped.

### Split-wave audit: CONFIRMED analysis bug in 5429ea1e (candidate cause of the referee spike and of hangs)
Dumps: `study\warp_5429ea1e\` (r886), `study\warp_37eda09a\`. Checker: `study\chk_split.py` (barrier / branch-provenance classifier) plus the ad-hoc scans in this session.

Results for 5429ea1e (split-wave):
- 298 blocks, 84 workgroup barriers in 78 blocks.
- 73 half-local conditional branches (condition = a subgroup-scope ballot, `EmitHostBallotWord`). None directly controls a barrier, so the original rule works on its own terms.
- 41 whole-wave branches (condition derived from the LDS exchange).
- 8 branches that control barriers have conditions loaded from read-only buffers (2, 11, 13, 16; only b6 is written). They are wave-uniform and safe.
- **One barrier-controlling branch is NOT safe: block %153 (controls 3 barriers).** Its condition derives from a U32 Phi:
  ```
  %151: if (ballot_own_half(!p) != ~0)      // half-local branch, %10375
  %152:     idx = buffers[13][...]           // scalar buffer load (%10384)
  %153: idx = phi(0xFFFFFFFF from %151, %10384 from %152)   // %10385
        if (idx >= 0) { ... 3 workgroup barriers ... }     // native scalar branch
  ```
  A half whose lanes all fail `p` takes `idx = -1` and SKIPS the three barriers. The other half takes `idx = loaded` and executes them. Barriers are anonymous (count-based), so the arriving half's barrier then pairs with that other half's NEXT barrier. Exchange slots, parities and ballots are then read at the wrong time or from the wrong exchange: some lanes get wrong values (a localized artefact like the black spike from the head) or the shader hangs at a barrier that never completes.

Why the analysis missed it (`SplitWaveLocalInstructions`, spirvEmitterAnalysis.cpp ~504-535): dependence on local conditions is tracked only through U1 `Phi`, `LogicalAnd/Or/Xor/Not`, `SelectU1` and `Identity`. A non-U1 `Phi` (`if (inst.GetType() != U1) continue;`) and any arithmetic or compare (`default: continue`) drop the dependence. The branch `idx >= 0` therefore looked independent of the local condition at %151, so it was never forced whole-wave.

**Fix (patch in the study copy, built 14:13):** in the same function, propagate through ALL Phi types and through every other opcode (union of the argument sets). Conservative, but sound. The cost is that some local branches become whole-wave (fewer skipped halves, slightly more exchanges). The 73-local-branch count from the checker is the thing to compare after the rebuild.

**Zero-code A/B for the user, while the patch is pending:** `KYTY_WAVE64_LOCAL_BRANCHES=0` should make the spike disappear, if this is the cause.

## 14:17 Split-wave fix: patch and numbers
Patch: `lab\study\splitwave_scalar_dependence.patch`. It is a diff against main `src` (spirvEmitterAnalysis.cpp, `SplitWaveLocalInstructions`):
1. `ConditionRef` also merges the dependence of its arguments.
2. `Phi` of ANY type propagates (was U1 only).
3. Every other opcode unions its arguments' dependence (was `default: continue`).
So a scalar branch on a value that came out of a half-local branch forces that local branch whole-wave.

Effect on 5429ea1e (split-wave): half-local branches 73 → 8, whole-wave 41 → 80. Barriers stay at 84 (the whole-wave ballots reuse existing exchanges); ballots 143 → 78. The branch at block %151 was local before the patch.

Full bench (split-wave list on), baseline → patched, 521 shaders compared by full hash:
- `--validate`: 649 of 649 `val=ok`, 0 other.
- Only 5429ea1e changes: regs 168 → 168, code 177536 → 207616 B (+17%). 37eda09a, 0df40019 and the other hot shaders are byte-identical.
- One other shader gained a register (occupancy down 1; hash not identified yet).

Caveat: this is deliberately conservative, since it propagates through all ops. Most of the old speedup from local branches in 5429ea1e is gone. A tighter variant (propagate only through Phi and integer/bool ops feeding scalar-kind branches) could keep more local branches. Worth doing only if the +17% code shows up as slower in the game.

Not verified in game (rule 1). the user needs to check whether the referee spike is gone with the patched build. Alternative without a rebuild: `KYTY_WAVE64_LOCAL_BRANCHES=0`.
