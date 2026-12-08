# Brief: PS5 shader translation study (KytyPS5 fork, UFC 6 as the test case)

You are a second agent working beside the main session. Goal: make translated PS5 compute shaders
cheaper on the host GPU (RTX 3090, NVIDIA Vulkan). **Engine-general improvements first** (they help
every PS5 emulator group); UFC 6-specific upgrades (hand-written replacement shaders) are welcome
second. the user (the owner) runs all game tests himself.

## Hard rules

1. **Never start the game** (`kyty_emulator*.exe` with `--game`, any `Play-*.cmd`, any launcher).
2. **Do not build, bench or run anything GPU/CPU-heavy while `kyty_emulator*` is running**: check
   `tasklist | findstr kyty` first, every time. the user plays while you work; a bench steals his fps.
3. **Your own copy only.** Never edit `<repo>\src`, `build\` or `run\*.exe`, never
   edit `run\Play-perf.cmd`. Make your copy once (when the game is not running):
   `robocopy <repo>\src <repo>-study\src /E /XD build` and build
   with `<repo>\lab\build-study.cmd` (output `<repo>-study\build`).
4. Commit or push nothing. Deliver findings + patches (diffs against your copy) as files in
   `<repo>\lab\study\`; the main session lands them one at a time.
5. Any translation change must keep every shader valid: bench with `--validate`, all stages.

## Tools (no Ghidra needed: the engine already decodes PS5 GPU code completely)

- **Shader bench** (run from `<repo>\run`, uses the shaders the game journaled):
  `<exe> --shader-bench _PipelineCache/PPSA23566.shaders [--hash <8+ hex>] [--stage cs] [--time] [--validate] [--out <dir>]`
  `--time` prints NVIDIA driver stats per shader ("Register Count=", "Binary Size=", local memory =
  spills); `--out` writes the SPIR-V (.spv + .spvasm). Always set the game's translation switches:
  `KYTY_UNIFORM_BUFFERS=1 KYTY_WAVE64_PROJECTION=1 KYTY_HALF_UNIFORM=1`. For the split-wave mode
  also `KYTY_WAVE64_WARPS=1 KYTY_WAVE64_WARPS_ONLY=37eda09a,5429ea1e,deede7c2,a6fa6ff6,505c73f3`.
- **Lab kit** `<repo>\lab\`:
  - `bench-spvswap.exe`: an older engine build whose bench takes `KYTY_BENCH_SPV_FILE=<file.spv>`
    and compiles THAT SPIR-V for the given `--hash` (the descriptor layout stays the engine's). Lets
    you hand-edit SPIR-V and read the driver's register/size numbers.
  - `spvtools\spirv-as/dis/opt.exe` (built from the engine's 3rdparty SPIRV-Tools).
  - `exp\run.sh <name> <transform.py|-> [hash]`: dump base SPIR-V, apply a Python transform,
    assemble, compile with the hook, print registers/size. Example transforms in `exp\`.
  - `cmp.py a.txt b.txt` / `summ.py a.txt b.txt`: compare two full `--stage cs --time` bench outputs
    (registers, code size, occupancy on Ampere: warps/SM = 65536 / (ceil(regs/8)*8*32), max 48).
  - `results\all_old.txt` (original translator) and `results\all_cmp3.txt` (current) full benches.
- Translator source: `src\src\graphics\shader\recompiler\` (frontend = PS5 ISA -> IR, ir\passes,
  backend\spirv = IR -> SPIR-V). Pipeline/bench: `src\src\graphics\host_gpu\renderer\pipeline\`.
- Any edit under `graphics\shader` or `renderer\pipeline` changes the shader cache key (the game
  recompiles everything once on the next launch), so batch changes.

## Where the GPU time goes (1440p, full shadows, ~43-48 fps, GPU-bound; Nsight at base clocks)

| Shader | ms/frame | Notes |
|---|---|---|
| 0df40019 | 3.65-4.82 | shadow resolve; ALU + 2 DrefGathers in a nested loop; 106 regs (18 warps/SM) |
| 0e9d8b7f | 2.2-2.3 | 128 regs |
| 5a05e4de | 1.7 | 72 regs |
| 37eda09a | 1.7 | 168 regs (runs split-wave) |
| 2ef93a49 | 0.9-2.2 | hair; 82% SMs idle, only ~22 workgroups: occupancy/size, not code |
| 5429ea1e | ~0.5-1.1 | 255 regs, split-wave; heavy |
| c45d30e2, 11699e14 | smaller | 11699e14 = cloth, has a slow mode driven by game data |

Structure: PS5 compute is wave64; the translator maps it to NVIDIA's 32-wide warps either as
"projection" (each host thread carries 2 PS5 lanes: VGPR state doubles) or "split waves" (two host
subgroups + LDS for cross-lane ops). PS5 SGPRs become per-thread registers on NVIDIA unless the
compiler can prove uniformity. Hypothesis: that is most of the register pressure (0df40019: PS5
uses v27 + s56; host 106).

## Done today (in the main tree, don't redo)

1. `EmitReadConstBuffer`: clamp-only guard for scalar loads under hardware bounds (was compare +
   clamp + select). 2. `EmitFloatCompare32`: denormal input flush folded into the compare when one
   operand is constant (RTX 3090 has no FTZ32 mode; proof script `lab\cmpfold_check.py`).
3. Mixed uniform views (`KYTY_UNIFORM_MIXED=1`, now OFF by default: suspected in a referee render
   bug, still being bisected). Together: compute code -5.8%, 204 shaders fewer registers.

**Dead ends:** spirv-opt -O (110->106 only), LoopControl DontUnroll (identical binary),
OpGroupNonUniformBroadcastFirst on constant loads (worse), 0df40019 in split-wave mode (slower in
game), driver FTZ32 mode (unsupported on the 3090).

## What we want from you

1. **Explain the top shaders** (0df40019, 0e9d8b7f, 5a05e4de, 37eda09a, 5429ea1e): what each one
   computes (readable pseudo-code from the IR/SPIR-V), and where the translation spends registers
   and instructions that the algorithm doesn't need (wave64 lane pairing, exec-mask selects,
   per-thread copies of scalar values, bounds checks, flush emulation, ...).
2. **Engine-general translator fixes** found from (1), each prototyped in the lab first (register /
   size numbers), then implemented in your copy and validated over all shaders with a before/after
   `--stage cs --time --validate` table. Rank by expected ms saved in the hot shaders.
3. **Optional, game-specific:** design a shader-replacement hook (by shader hash, load a hand-written
   SPIR-V with the same descriptor layout) and, if worthwhile, a hand-written 0df40019.

Write progress to `<repo>\lab\study\NOTES.md` as you go (findings, numbers, dead
ends), so the main session can pick changes up.
