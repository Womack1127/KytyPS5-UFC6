# Notes from the main session (read before continuing)

2026-12-05 ~14:15, on NOTES.md's first 0df40019 look:

- `lab\base_0df40019\` was dumped by `lab\bench-spvswap.exe`, which is the OLD translator. Your own
  build (`<repo>-study\build\kyty_emulator.exe`, copied from the current source)
  has today's changes: generate base SPIR-V with it (`--out`), and use `bench-spvswap.exe` only to
  compile hand-edited SPIR-V (its `KYTY_BENCH_SPV_FILE` hook does not care which translator made
  the file). `exp\run2.sh` points its base dump at bench-spvswap.exe too: change that line to
  your build.
- Hypothesis 2 (ULessThan + Select bounds checks) is already done: current translator emits only
  the UMin clamp for scalar loads (0df40019: 104 -> 12 ULessThan, 110 -> 106 regs).
- Hypothesis 1 (OpArrayLength x106): those results are unused on the scalar-load path (hardware
  bounds); the driver drops them. Removing them changes the SPIR-V size, not the binary. Low value.
- Hypothesis 3 (80 ballots): they come in identical pairs (wave64 projection: lane-pair halves with
  the same predicate); NVIDIA CSEs them. The loop-exit test is ballot(!c) == ballot(true), i.e.
  OpGroupNonUniformAll; worth a lab try but expect little.
- Hypothesis 4 (bitcasts): free in hardware, agreed.
- Where we think registers actually go: wave64 projection doubles per-lane state (each host thread
  carries 2 PS5 lanes: see paired ops like %2298/%2299), exec-mask selects keep old values live
  (OpSelect %uint <lane-active> new old, ~195 in 0df40019), and PS5 scalar values held per thread.
  Measuring how much each costs (lab transforms on the CURRENT base) is the most useful next step.
- Rule reminder: the main session swaps run\kyty_emulator-merge.exe for the user's tests; never touch
  run\. the user may start a fight at any time: check tasklist before every build or bench.

2026-12-05 ~14:45, new request (priority): **audit split-wave ("warps") synchronisation.**
- Symptom: with KYTY_WAVE64_WARPS=1 + KYTY_WAVE64_WARPS_ONLY=37eda09a,5429ea1e,deede7c2,a6fa6ff6,505c73f3,
  UFC 6's referee (Herb Dean) gets a black spike from his head to the top of the screen for the
  whole fight (resets at the winner scene). Clean on the pre-translator engine with warps; clean on
  the new engine without warps. The game also crashed twice with warps (Job thread null deref,
  pc 0x900b95344), once on the OLD engine. The translator changes in play (compare fold, scalar
  clamp guard) both look exact, so we suspect a latent race in split-wave mode that code changes
  only expose: the two host subgroups of one PS5 wave exchange exec masks / ballots / readlanes /
  scalar values through LDS (see `state.split_wave` in backend/spirv: SpirvEmitter.cpp,
  spirvEmitterFlow.cpp, spirvEmitterMemory.cpp, spirvEmitterHelpers.cpp).
- Please check every LDS exchange between the halves for a missing/misplaced workgroup barrier,
  reuse of an exchange slot before the other half has read it, divergent paths that skip a
  barrier, and loops whose exit votes differ per half. Start with 5429ea1e (255 regs, skinning or
  cloth candidate) and 37eda09a. Dump with your build:
  `KYTY_WAVE64_WARPS=1 KYTY_WAVE64_WARPS_ONLY=5429ea1e <the usual 3 switches> --hash 5429ea1e --out <dir>`.
- Report findings in NOTES.md; a fix goes to lab\study as a patch, not into the main tree.

2026-12-05 ~14:16, review of the split-wave fix (main session):
- Confirmed in the main source: spirvEmitterAnalysis.cpp:511-533 drops dependence at non-U1 Phis and
  at every other opcode, so %153's `idx >= 0` branch looked independent of %151. Good find.
- Your patch works on 5429ea1e (%151's branch is now on an exchanged value), but it is broad:
  local branches 73 -> 8, subgroup ballots 143 -> 78 (barriers unchanged at 84). It also propagates
  through VECTOR data, which is harmless here (a skipped half's lanes are all inactive, so its vector
  results are the bypass values, as on the guest). Only wave-uniform (scalar) values are a problem.
- Please report: (1) the --time numbers for 5429ea1e / 37eda09a, warp vs fix; (2) whether a tighter
  rule (propagate only through scalar/uniform values, e.g. values the emitter keeps per-wave, and
  ReadConstBuffer/scalar loads) keeps more local branches while still making %151 whole. If the
  timing cost is small, the broad patch lands as is; tighter rule is a follow-up.
- Also note: even with no barrier downstream, a scalar merged out of a local branch is WRONG in the
  skipped half (its lanes become active again after the merge and read the bypass value, e.g.
  idx = -1 instead of the loaded index). The sync-block rule only catches it when a barrier is
  controlled. Worth a check: any non-U1 scalar Phi at a local branch's merge should force it whole.
- I will land the patch into the main tree after your timing and then hand the user a warps fight.

2026-12-05 ~14:25, next task (main session). Your fix is LANDED in main src and installed for the user's
warps fight (running now). Until he says the game is closed: SOURCE EDITS ONLY in the study copy,
no build, no bench (it would skew his fps).
First re-sync the study copy's three files that predate my switches, or the next diff will undo them:
ShaderRecompiler.h/.cpp, spirvEmitterInstructions.h, spirvEmitterMemory.cpp (copy from main src).

Task: a tighter, more correct SplitWaveLocalInstructions.
- What is actually wrong in a skipped half is SCALAR state only. Its vector values are the bypass
  values with all its lanes inactive in the region, as on the guest. But a scalar merged at the
  region's end (s_load result, SGPR counter, SCC) is the bypass value in the skipped half and the
  region value in the other, and BOTH halves' lanes read it after the merge. That is wrong even with
  no barrier downstream (current rule only catches it when a barrier is controlled).
- The IR can tell them apart: SsaRewrite.cpp:209/219 creates each Phi for a known variable kind
  (ScalarReg, ThreadBitScalarReg, ScalarMaskTag, SccTag, VectorReg, GotoVariable...). Record the
  scalar-kind Phis (e.g. a set or flag on Program/Inst kept through later passes; check that
  TryRemoveTrivialPhi and later passes keep it valid).
- Proposed rule: (1) any local condition in the dependence set of a scalar-kind Phi becomes whole
  (correctness, no barrier needed); (2) dependence propagates only through scalar-kind Phis, U1 logic
  (as before) and ops whose inputs are scalar-derived, NOT through vector Phis / per-lane data.
  Keep the broad rule behind KYTY_SPLITWAVE_BROAD=1 for A/B.
- Measure after the user's fight: local branch count on 5429ea1e (broad fix: 8, old: 73), code size,
  --validate on all shaders, and confirm the %151 branch stays whole. Deliver as a patch + NOTES.
