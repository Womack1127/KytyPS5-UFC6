rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
@rem Play-c26: Play-perf with the cloud-26 test engine (lab\gemini-return\cloud-26). Set the cloud-26 switches in the calling shell. Daily Play-perf is untouched.
@echo off
rem Fight profile at native 1080p (Play-perf.cmd 900 for 900p): the launcher's settings (test engine, fullscreen,
rem speed set, submit interval, async pipelines, no frame cap, GPU profiler) plus what the two heaviest compute
rem shaders read and write. Play a fight for 2 minutes, then close the game. Log: _Logs\<time>_perf.log
setlocal
cd /d "%~dp0"
rem default native 1080p (the white 3D menu was the async-pipeline skip of a 128x128 LUT draw, fixed
rem 2026-12-04); "plus" = 1080p+ (1.0125, 1944x1096), "900" = 900p
set TAG=_c26
set DISP=8BB59807
for %%a in (%*) do if /i "%%a"=="900" set DISP=9395A007
for %%a in (%*) do if /i "%%a"=="plus" set DISP=67CB9807
rem "1440": renders 2560x1440 (1.3333, PORTHEON's own constant) and scales to the 1080p video out.
for %%a in (%*) do if /i "%%a"=="1440" (set DISP=E3BE9807& set TAG=%TAG%_1440)
rem "fullshadows": the game's own shadow maps (PORTHEON's "Shadows quarter" patches left out).
set FULLSHADOWS=
for %%a in (%*) do if /i "%%a"=="fullshadows" (set FULLSHADOWS=1& set TAG=%TAG%_fullshadows)
rem "churn": logs every image created or freed (image-churn lines) to find images rebuilt each frame.
for %%a in (%*) do if /i "%%a"=="churn" (set KYTY_DEBUG_IMAGE_CHURN=1& set TAG=%TAG%_churn)
rem "refresh": from 2:00 to 2:10 after launch, each refresh and upload of an image of 1 MiB or more, with the
rem shader that marked it (image-refresh lines; be in the fight by then).
for %%a in (%*) do if /i "%%a"=="refresh" (set KYTY_DEBUG_IMAGE_REFRESH=min:100000& set KYTY_DEBUG_GPU_TIMELINE=120:10& set TAG=%TAG%_refresh)
rem "queuesync": from 2:00 to 2:10 after launch, every guest queue slice start/end, label write and
rem WAIT_REG_MEM (queue-sync lines) plus 5 s per-queue counts (queues: lines), for the async compute
rem design (_Logs folder, async_compute_design_20261205.md). Be in the fight by then.
for %%a in (%*) do if /i "%%a"=="queuesync" (set KYTY_DEBUG_QUEUE_SYNC=1& set KYTY_DEBUG_QUEUES=1& set KYTY_DEBUG_GPU_TIMELINE=120:10& set TAG=%TAG%_queuesync)
rem "nofold": KYTY_COMPARE_FOLD=0, the translator flushes denormal compare operands explicitly again
rem (bisect of the referee black bar seen with warps, 2026-12-05). Changes the translation: one recompile.
for %%a in (%*) do if /i "%%a"=="nofold" (set KYTY_COMPARE_FOLD=0& set TAG=%TAG%_nofold)
rem "noclamp": KYTY_SCALAR_CLAMP=0, scalar constant loads get the previous compare guard back
rem (bisect of the referee black bar seen with warps, 2026-12-05). Changes the translation: one recompile.
for %%a in (%*) do if /i "%%a"=="noclamp" (set KYTY_SCALAR_CLAMP=0& set TAG=%TAG%_noclamp)
rem "warps" anywhere: run eligible wave64 compute as two host warps (half the registers per thread),
rem only the heavy shaders (0df40019 left out 2026-12-05: with the shaders set it is 2.35 ms without warps
rem against 3.31 ms with them, fights 000741 / 002524). "warpsall": every eligible shader (hung at boot in c4ecee421e521de6
rem before the 18:29 engine made the loop fault exit wave-wide).
for %%a in (%*) do if /i "%%a"=="warps" (set KYTY_WAVE64_WARPS=1& set KYTY_WAVE64_WARPS_ONLY=37eda09a,5429ea1e,deede7c2,a6fa6ff6,505c73f3& set TAG=%TAG%_warps)
for %%a in (%*) do if /i "%%a"=="warpsall" (set KYTY_WAVE64_WARPS=1& set KYTY_WAVE64_WARPS_ONLY=& set TAG=%TAG%_warpsall)
rem "ubo": constant-only buffers read through uniform views (constant cache, KYTY_UNIFORM_BUFFERS).
rem Changes the translation, so it is a separate fight: compare GPU zones with a fight without it.
rem The first run recompiles the pipelines.
for %%a in (%*) do if /i "%%a"=="ubo" (set KYTY_UNIFORM_BUFFERS=1& set TAG=%TAG%_ubo)
rem "shaders": ubo + wave64 projection + half-uniform dedup (the Pro profile's switch). Bench 2026-12-04:
rem 0df40019 -25% code 128->110 regs, 11699e14 spill 416->208 B, 2ef93a49/d155c7c1 spill -> 0,
rem 37eda09a 239->168 regs; dbd07cb0 128->168 and 5a05e4de 64->72 regs worse. All 1135 shaders validate.
rem Single switches of the "shaders" set, to find a picture problem (2026-12-05: flashes between rounds
rem in the coach brief and at big impacts with all three on): "half", "proj" (and "ubo" above).
for %%a in (%*) do if /i "%%a"=="half" (set KYTY_HALF_UNIFORM=1& set TAG=%TAG%_half)
for %%a in (%*) do if /i "%%a"=="proj" (set KYTY_WAVE64_PROJECTION=1& set TAG=%TAG%_proj)
rem The "shaders" set is on by default since 2026-12-05 (the user: the flashes are worth the fps); "noshaders" turns it off.
set SHADERS=1
for %%a in (%*) do if /i "%%a"=="noshaders" set SHADERS=
if defined SHADERS (set KYTY_UNIFORM_BUFFERS=1& set KYTY_WAVE64_PROJECTION=1& set KYTY_HALF_UNIFORM=1& set TAG=%TAG%_shaders)
rem "pro": PS5 Pro mode, the game's PSSR2 upscale goes to DLSS (PORTHEON's model folder). PORTHEON's Pro
rem logs (1080p out): PSSR2 960x540 -> 1920x1080, DLSS performance, 1800 of 1800 requests taken.
set TRINITY=0
rem Pro's render scale and DLSS patches come from make_pro_patch.py (below the patch line).
for %%a in (%*) do if /i "%%a"=="pro" (set TRINITY=1& set KYTY_DLSS_DIR=%USERPROFILE%\Desktop\PORTHEON-5.1.1\games\UFC6\novo\dlss& set TAG=%TAG%_pro)
rem "basedlss": base PS5 mode (not Pro) with the game sent down its PSSR path, which the emulator answers
rem with DLSS (make_pro_patch.py's upscaler patches; quality/balanced/ultraperf/dlaa pick the preset, perf
rem default). An option only: native 1440p stays the baseline. Untested: base mode may refuse PSSR.
set BASEDLSS=
for %%a in (%*) do if /i "%%a"=="basedlss" (set BASEDLSS=1& set KYTY_DLSS_DIR=%USERPROFILE%\Desktop\PORTHEON-5.1.1\games\UFC6\novo\dlss& set TAG=%TAG%_basedlss)
rem Barrier-lite level 1 by default: the game's ~1100 flush events a frame no longer add a full GPU
rem barrier (A/B in one fight 2026-12-04: +4.1 fps median, faster in 14 of 14 pairs, picture clean).
set KYTY_GLOBAL_BARRIER_LITE=1
rem Compute chaining by default: dispatches between game flushes run without host barriers
rem (A/B 2026-12-04: fight stretches 46-55 fps on against 41-49 off, median +7.7 fps, picture fine).
set KYTY_COMPUTE_CHAIN=1
rem Chained dispatches skip image barriers that keep the layout (A/B Fight Now 2026-12-05: +1.8 fps median,
rem 16 of 24 pairs, p99 30 vs 38 ms, picture clean). "chainimg" A/Bs it.
set KYTY_CHAIN_IMAGE_SKIP=1
rem Colour images a storage write left in General are sampled in General (A/B Fight Now 2026-12-05: frames
rem over 20 ms 20.4% -> 17.4%, jitter 2.92 -> 2.34 ms; the black boxes at fight start were async shader
rem translation at fight start, not this: none in the next fight). "samplegeneral" A/Bs it.
set KYTY_SAMPLE_GENERAL=1
rem In-run A/B (one fight compares a switch on and off, 10 s each; then run ab-summary.ps1):
rem "barrier1": level 1 against the full flush barriers; "barrier2": level 2 against level 1.
set AB=
set ABTAG=
for %%a in (%*) do if /i "%%a"=="barrier1" (set KYTY_GLOBAL_BARRIER_LITE=1& set AB=barrierlite& set ABTAG=_ab-barrier1)
for %%a in (%*) do if /i "%%a"=="barrier2" (set KYTY_GLOBAL_BARRIER_LITE=2& set KYTY_GLOBAL_BARRIER_LITE_AB_OFF=1& set AB=barrierlite& set ABTAG=_ab-barrier2)
rem "unmap": unmaps drain the GPU only for GPU-written memory (KYTY_UNMAP_DRAIN_NEEDED) against the
rem registered-region rule.
for %%a in (%*) do if /i "%%a"=="unmap" (set KYTY_UNMAP_DRAIN_NEEDED=1& set AB=unmapdrain& set ABTAG=_ab-unmap)
rem (unmap A/B 2026-12-04: 12 of 18 pairs, median +0.3 fps: no gain while the GPU is the limit)
rem "padtrace": once a second, counts + last parameters of the game's scePad output calls (vibration,
rem trigger effects, light bar, motion) and AudioOut VIBRATION/PADSPK port activity (KYTY_PAD_TRACE).
for %%a in (%*) do if /i "%%a"=="padtrace" (set KYTY_PAD_TRACE=1& set TAG=%TAG%_padtrace)
rem "chain": consecutive dispatches without a game flush between them run without host barriers
rem (KYTY_COMPUTE_CHAIN), so a one-workgroup dispatch like 11699e14 overlaps the next ones.
rem "idle": a finished game submission goes to an idle GPU at once instead of waiting out the 1 ms
rem submit interval (on in this engine) against the old rule (graphicsRun.cpp FlushSlice).
for %%a in (%*) do if /i "%%a"=="idle" (set AB=idleflush& set ABTAG=_ab-idle)
rem "chainimg": a dispatch that continues a compute chain skips image barriers that keep the layout
rem (~350 image barriers a frame, 2026-12-05 barriers fight), A/B in the fight; check the picture.
for %%a in (%*) do if /i "%%a"=="chainimg" (set AB=chainimg& set ABTAG=_ab-chainimg)
rem "samplegeneral": a colour image a storage write left in General is sampled in General (no flip to
rem ShaderReadOnly and back); first try was smoother (slow frames -3.9 points) but showed black boxes
rem once; now the write -> sample barrier is kept in chains. A/B in the fight; check the picture.
for %%a in (%*) do if /i "%%a"=="samplegeneral" (set AB=samplegeneral& set ABTAG=_ab-samplegeneral)
rem "chaindeps": a game CS partial flush between compute dispatches waits only when a later dispatch
rem reads or writes what the earlier ones touched (KYTY_CHAIN_DEPS, dependency-tracked barriers).
rem "detiledirect": tiled textures re-read from memory are detiled straight into the image on the GPU
rem (KYTY_DETILE_DIRECT) instead of into a buffer plus a copy. Both join the in-fight A/B (together
rem when both are given); check the picture.
for %%a in (%*) do if /i "%%a"=="chaindeps" (set KYTY_CHAIN_DEPS=1& set AB=%AB%,chaindeps& set ABTAG=%ABTAG%_ab-chaindeps)
rem "flushdeps": chaindeps plus images placed by their cached guest range (KYTY_CHAIN_DEPS_IMAGES), A/B
rem chaindeps, and every 5 s why flushes could not be skipped (chain-deps / chain-flush lines).
for %%a in (%*) do if /i "%%a"=="flushdeps" (set KYTY_CHAIN_DEPS=1& set KYTY_CHAIN_DEPS_IMAGES=1& set KYTY_DEBUG_CHAIN_DEPS_STATS=1& set AB=%AB%,chaindeps& set ABTAG=%ABTAG%_ab-flushdeps)
for %%a in (%*) do if /i "%%a"=="detiledirect" (set KYTY_DETILE_DIRECT=1& set AB=%AB%,detiledirect& set ABTAG=%ABTAG%_ab-detile)
rem "uniform": the game's per-wave scalar values are re-read with a subgroup broadcast so the driver can
rem keep them in uniform registers (KYTY_UNIFORM_SCALARS; offline: 123 shaders fewer registers, 56 more,
rem many 255 -> 168, code -7.8%). Translation-time: on for the whole run, not part of the A/B.
for %%a in (%*) do if /i "%%a"=="uniform" (set KYTY_UNIFORM_SCALARS=1& set TAG=%TAG%_uniform)
rem "replace": hand-written SPIR-V for the shadow resolve 0df40019 (lab\study5, KYTY_SHADER_REPLACE). Used only
rem when the game's translation matches the file name exactly (logged "shader-replace:"), else the translation
rem stays. Bench 2026-12-05: bit-exact on synthetic inputs, 0.72 -> 0.43 ms typical. Check the shadows.
for %%a in (%*) do if /i "%%a"=="replace" (set KYTY_SHADER_REPLACE=%~dp0..\lab\study5\replace& set TAG=%TAG%_replace)
rem "pcfdump": saves 0df40019's buffers every 200th dispatch to _dispatch_dumps (as "cloth"), to check the
rem hand-written shader against real fight data offline.
for %%a in (%*) do if /i "%%a"=="pcfdump" (set KYTY_DEBUG_DISPATCH_INPUTS=0df40019f205c72d& set KYTY_DEBUG_DISPATCH_INPUTS_SAVE=1& set TAG=%TAG%_pcfdump)
rem "proset": the engine switches main.cpp sets only in PS5 Pro mode, in base mode, all six switched
rem together by the A/B flag (each has its own _OFF_FILE): chained indirect dispatches, narrower barriers,
rem partial image uploads, deferred GPU-result reads, GPU dirty tracking, labels joined with uploads.
rem Default since 2026-12-05 (A/B Fight Now: +2.6 fps median, faster in 39 of 51 pairs, p99 26 vs 28 ms,
rem frames over 20 ms 15.8% -> 13.8%; indirect-args barriers 113 -> 33 a frame).
set KYTY_INDIRECT_IN_CHAIN=1
set KYTY_LATER_ACCESS=1
set KYTY_GPU_WRITE_RANGES=1
set KYTY_DEFER_DIRTY_READS=1
set KYTY_GPU_DIRTY_TRACK=1
set KYTY_LABEL_JOIN_UPLOADS=1
rem The two Pro-only GPU-driven switches (main.cpp sets them only with KYTY_TRINITY_MODE=1): base
rem mode main menu drained the GPU ~49 times a frame reading indirect thread counts on the CPU.
set KYTY_INDIRECT_THREADS_GPU=1
set KYTY_WRITE_DATA_BACKED=1
rem Proved zero-regression switches promoted from tracy01 + idle01 (matching UFC6-Cheats.exe Daily):
set KYTY_VB_IB_CACHE=1
set KYTY_DYNAMIC_STATE_CHAIN=1
set KYTY_WRITE_DATA_SPLIT=1
set KYTY_FILL_BATCH=1
set KYTY_THREADCOUNT_MERGE=1
set KYTY_THREADCOUNT_CPU=1
rem barriers19 (cloud-19a) on by default since 2026-12-07 to match the Daily launcher (A/B 001127: +0.28 fps median,
rem p99 34.8 -> 32.1 ms, no glitches). The barriers19ab / upscalerbar / uploadbar / tilerbar / shaderbar words still A/B them.
set KYTY_UPSCALER_BARRIER_NARROW=1
set KYTY_UPLOAD_BATCH_NARROW=1
set KYTY_FILL_BATCH_NARROW=1
set KYTY_TILER_BARRIER_NARROW=1
set KYTY_SHADER_BARRIER_NARROW=1
rem tcbatch + tctrust on by default since 2026-12-07 (the user OK; blind A/B 102321: +2.8 fps, jitter 2.49 vs 2.97 ms,
rem >20 ms frames 42 vs 52%; always-on fight 103059 clean at DLAA). One stall episode at Quality 3D (103854), not
rem seen again. The in-game menu (LB+RB+Start) switches it off live; the "tcbatch" word still A/Bs it.
if not defined KYTY_THREADCOUNT_BATCH set KYTY_THREADCOUNT_BATCH=1
if not defined KYTY_THREADCOUNT_BATCH_TRUST_CHAIN set KYTY_THREADCOUNT_BATCH_TRUST_CHAIN=1
rem cloud-22's four command-thread cuts on by default since 2026-12-07 (the user OK; blind A/B 125451, B=on picked:
rem 49.7 vs 48.0 fps, jitter 1.97 vs 2.57 ms, >20 ms frames 39 vs 49%; verify 130500: 0 diffs). The "c22" word
rem still A/Bs them. Commit dedup (KYTY_COMMIT_DEDUP) stays off: it skipped 0.1% of sets.
if not defined KYTY_CROSS_BUFFER_CACHE set KYTY_CROSS_BUFFER_CACHE=1
if not defined KYTY_REFRESH_FAST set KYTY_REFRESH_FAST=1
if not defined KYTY_SAMPLER_GROUP set KYTY_SAMPLER_GROUP=1
if not defined KYTY_STAGE_RECORD_FAST set KYTY_STAGE_RECORD_FAST=1
for %%a in (%*) do if /i "%%a"=="proset" (set KYTY_INDIRECT_IN_CHAIN_OFF_FILE=%~dp0_ab_off.flag& set KYTY_LATER_ACCESS_OFF_FILE=%~dp0_ab_off.flag& set KYTY_GPU_WRITE_RANGES_OFF_FILE=%~dp0_ab_off.flag& set KYTY_DEFER_DIRTY_READS_OFF_FILE=%~dp0_ab_off.flag& set KYTY_GPU_DIRTY_TRACK_OFF_FILE=%~dp0_ab_off.flag& set KYTY_LABEL_JOIN_UPLOADS_OFF_FILE=%~dp0_ab_off.flag& set AB=proset& set ABTAG=_ab-proset)
for %%a in (%*) do if /i "%%a"=="chain"(set KYTY_COMPUTE_CHAIN=1& set AB=computechain& set ABTAG=_ab-chain)
rem "ldsprune": drops the LDS-wait subgroup barriers no LDS access can race across (KYTY_LDS_WAIT_PRUNE;
rem cloth 11699e14 116 -> 48, 168 shaders change, all validate). Watch for the old blue haze.
for %%a in (%*) do if /i "%%a"=="ldsprune" (set KYTY_LDS_WAIT_PRUNE=1& set TAG=%TAG%_ldsprune)
rem "cloth": saves the cloth solver's (11699e14) buffers every 200th dispatch to _dispatch_dumps
rem (CPU copies, no GPU drain) to compare its inputs in fast and slow mode. Note what happens in the
rem fight when it slows down (round break, replay, knockdown).
for %%a in (%*) do if /i "%%a"=="cloth" (set KYTY_DEBUG_DISPATCH_INPUTS=11699e14b6c65766& set KYTY_DEBUG_DISPATCH_INPUTS_SAVE=1& set KYTY_DEBUG_PUSH_DUMP=11699e14b6c65766& set TAG=%TAG%_cloth)
rem "procapture": the Pro targets of cloud-11..13 and the cloth solver: buffers (read back from the GPU,
rem so slow) and push words of dispatches #0..23 and every 200th, for offline harnesses; buffers over 1 MiB
rem (up to 64) at #0, #1 and every 2000th. Use with "pro".
for %%a in (%*) do if /i "%%a"=="procapture" (set KYTY_DEBUG_DISPATCH_INPUTS=ba78160c39d50f77,0e9d8b7fb18a29a8,2ef93a49dbbed099,11699e14b6c65766& set KYTY_DEBUG_DISPATCH_INPUTS_SAVE=1& set KYTY_DEBUG_DISPATCH_INPUTS_READBACK=1& set KYTY_DEBUG_DISPATCH_INPUTS_BIG_MIB=64& set KYTY_DEBUG_PUSH_DUMP=ba78160c39d50f77,0e9d8b7fb18a29a8,2ef93a49dbbed099,11699e14b6c65766& set TAG=%TAG%_procapture)
rem "c15capture": same capture for the cloud-15 compute targets (049c677f, c93a1918, d155c7c1) and the hair
rem 2ef93a49 (its replacement is off, so the translation runs: real inputs for the cloud-13b hang test). Use with "pro".
for %%a in (%*) do if /i "%%a"=="c15capture" (set KYTY_DEBUG_DISPATCH_INPUTS=049c677f85fc3962,c93a1918c8745a34,d155c7c1f2043241,2ef93a49dbbed099& set KYTY_DEBUG_DISPATCH_INPUTS_SAVE=1& set KYTY_DEBUG_DISPATCH_INPUTS_READBACK=1& set KYTY_DEBUG_DISPATCH_INPUTS_BIG_MIB=64& set KYTY_DEBUG_PUSH_DUMP=049c677f85fc3962,c93a1918c8745a34,d155c7c1f2043241,2ef93a49dbbed099& set TAG=%TAG%_c15capture)
rem "c16capture": same capture for the five unreplaced compute shaders from Nsight 153031 (c45d30e2, 5429ea1e,
rem df673177, bd01272b, 78f6d988). Use with "pro".
for %%a in (%*) do if /i "%%a"=="c16capture" (set KYTY_DEBUG_DISPATCH_INPUTS=c45d30e208a5eafb,5429ea1e35018eb5,df673177243d1173,bd01272b30f8f199,78f6d988020c9665& set KYTY_DEBUG_DISPATCH_INPUTS_SAVE=1& set KYTY_DEBUG_DISPATCH_INPUTS_READBACK=1& set KYTY_DEBUG_DISPATCH_INPUTS_BIG_MIB=64& set KYTY_DEBUG_PUSH_DUMP=c45d30e208a5eafb,5429ea1e35018eb5,df673177243d1173,bd01272b30f8f199,78f6d988020c9665& set TAG=%TAG%_c16capture)
rem "c17capture": dispatch inputs + push dumps for Nsight 221445 compute targets (505c73f3, 9030fc64, a31f7bf9,
rem ca552b5b, fea7abc8). Use with "pro".
for %%a in (%*) do if /i "%%a"=="c17capture" (set KYTY_DEBUG_DISPATCH_INPUTS=505c73f3aa713b00,9030fc64062e3620,a31f7bf9cc65e227,ca552b5bf4a57833,fea7abc8f8264e95& set KYTY_DEBUG_DISPATCH_INPUTS_SAVE=1& set KYTY_DEBUG_DISPATCH_INPUTS_READBACK=1& set KYTY_DEBUG_DISPATCH_INPUTS_BIG_MIB=64& set KYTY_DEBUG_PUSH_DUMP=505c73f3aa713b00,9030fc64062e3620,a31f7bf9cc65e227,ca552b5bf4a57833,fea7abc8f8264e95& set TAG=%TAG%_c17capture)
rem "menucapture": dispatch inputs + push dumps for menu-only heavy shaders (f390c8f7, 423a08a8, 683ae5d7,
rem 1cbda4f8, ade917ed, 90930ed3, 0aa722a9, 17352139, 1c756d6c) for cloud-18-menu.
for %%a in (%*) do if /i "%%a"=="menucapture" (set KYTY_DEBUG_DISPATCH_INPUTS=f390c8f7f6df562c,423a08a8032c6233,683ae5d72270dbab,1cbda4f8babf50a0,ade917edf1af1123,90930ed3f1944fcb,0aa722a928878959,17352139aaa5233c,1c756d6cae2b996f& set KYTY_DEBUG_DISPATCH_INPUTS_SAVE=1& set KYTY_DEBUG_DISPATCH_INPUTS_READBACK=1& set KYTY_DEBUG_DISPATCH_INPUTS_BIG_MIB=64& set KYTY_DEBUG_PUSH_DUMP=f390c8f7f6df562c,423a08a8032c6233,683ae5d72270dbab,1cbda4f8babf50a0,ade917edf1af1123,90930ed3f1944fcb,0aa722a928878959,17352139aaa5233c,1c756d6cae2b996f& set TAG=%TAG%_menucapture)
rem "barriers": each drain-stats block lists host pipeline barriers, render pass begins and timestamps
rem per frame by the code path that records them, with their stage masks (KYTY_DEBUG_BARRIER_SOURCES).
for %%a in (%*) do if /i "%%a"=="barriers" (set KYTY_DEBUG_BARRIER_SOURCES=1& set TAG=%TAG%_barriers)
rem "breakers": every 20000 compute-chain flushes, the 12 most common call stacks that end a chain
rem (chain-breakers lines; resolve with llvm-symbolizer against the matching kyty_emulator.pdb).
for %%a in (%*) do if /i "%%a"=="breakers" (set KYTY_DEBUG_CHAIN_BREAKERS=1& set TAG=%TAG%_breakers)
rem "asyncqueue": the cloth solver (11699e14) runs on a second, compute-only Vulkan queue so it overlaps
rem the graphics work (KYTY_ASYNC_QUEUE, lab\study6\NOTES.md), A/B against the graphics queue.
rem "asyncwide": also the low-occupancy shaders from Nsight 232025 (dispatches with images are refused).
for %%a in (%*) do if /i "%%a"=="asyncqueue" (set KYTY_ASYNC_QUEUE=1& set AB=%AB%,asyncqueue& set ABTAG=%ABTAG%_ab-asyncqueue)
for %%a in (%*) do if /i "%%a"=="asyncwide" (set KYTY_ASYNC_QUEUE_SHADERS=11699e14,2ef93a49,9030fc64,db3e5243,4822922f,0c7e4ec4,7e80065d,693dedc2& set TAG=%TAG%_asyncwide)
rem tracy-01 (cloud, 2026-12-06; lab	racy01): per-draw switches, default off, each A/B by the flag file.
rem "vbib": vertex/index buffer lookups cached + repeated binds skipped (KYTY_VB_IB_CACHE).
rem "dynstate": viewport/scissor/depth dynamic state skipped when nothing changed (KYTY_DYNAMIC_STATE_CHAIN).
rem "wdsplit": WRITE_DATA split into same-page chunks, so the menu write fault (~29 ms a frame) goes (KYTY_WRITE_DATA_SPLIT).
rem "tracy01": all three together. Use one A/B word per run, or the A/B windows mix their effects.
rem "bufkeep": the engine's own buffer keep (KYTY_BUFFER_KEEP, A/B built in). "drawmemo": draw memo for the
rem whole run (no A/B); "drawmemoverify" also prepares each draw the normal way and logs differences.
for %%a in (%*) do if /i "%%a"=="vbib" (set KYTY_VB_IB_CACHE=1& set KYTY_VB_IB_CACHE_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,vbib& set ABTAG=%ABTAG%_ab-vbib)
for %%a in (%*) do if /i "%%a"=="dynstate" (set KYTY_DYNAMIC_STATE_CHAIN=1& set KYTY_DYNAMIC_STATE_CHAIN_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,dynstate& set ABTAG=%ABTAG%_ab-dynstate)
for %%a in (%*) do if /i "%%a"=="wdsplit" (set KYTY_WRITE_DATA_SPLIT=1& set KYTY_WRITE_DATA_SPLIT_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,wdsplit& set ABTAG=%ABTAG%_ab-wdsplit)
for %%a in (%*) do if /i "%%a"=="tracy01" (set KYTY_VB_IB_CACHE=1& set KYTY_VB_IB_CACHE_OFF_FILE=%~dp0_ab_off.flag& set KYTY_DYNAMIC_STATE_CHAIN=1& set KYTY_DYNAMIC_STATE_CHAIN_OFF_FILE=%~dp0_ab_off.flag& set KYTY_WRITE_DATA_SPLIT=1& set KYTY_WRITE_DATA_SPLIT_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,tracy01& set ABTAG=%ABTAG%_ab-tracy01)
rem idle-01 (Gemini, GPU idle between commands), each toggled every 10 s by the A/B:
rem "fillbatch": a label mirror's per-dword fills behind one barrier pair (KYTY_FILL_BATCH).
rem "tcmerge": thread-count pass on the chain handle, its barrier replaces the write-hazard one (KYTY_THREADCOUNT_MERGE).
rem "tccpu": thread-count args on pages the GPU has not written converted on the CPU, no pass (KYTY_THREADCOUNT_CPU).
rem "idle01": all three. "fillsites": fills per caller every 10 s (diagnostic, also set by the four words above).
for %%a in (%*) do if /i "%%a"=="fillsites" (set KYTY_DEBUG_FILL_SITES=1)
for %%a in (%*) do if /i "%%a"=="fillbatch" (set KYTY_DEBUG_FILL_SITES=1& set KYTY_FILL_BATCH=1& set KYTY_FILL_BATCH_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,fillbatch& set ABTAG=%ABTAG%_ab-fillbatch)
for %%a in (%*) do if /i "%%a"=="tcmerge" (set KYTY_DEBUG_FILL_SITES=1& set KYTY_THREADCOUNT_MERGE=1& set KYTY_THREADCOUNT_MERGE_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,tcmerge& set ABTAG=%ABTAG%_ab-tcmerge)
for %%a in (%*) do if /i "%%a"=="tccpu" (set KYTY_DEBUG_FILL_SITES=1& set KYTY_THREADCOUNT_CPU=1& set KYTY_THREADCOUNT_CPU_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,tccpu& set ABTAG=%ABTAG%_ab-tccpu)
for %%a in (%*) do if /i "%%a"=="idle01" (set KYTY_DEBUG_FILL_SITES=1& set KYTY_FILL_BATCH=1& set KYTY_FILL_BATCH_OFF_FILE=%~dp0_ab_off.flag& set KYTY_THREADCOUNT_MERGE=1& set KYTY_THREADCOUNT_MERGE_OFF_FILE=%~dp0_ab_off.flag& set KYTY_THREADCOUNT_CPU=1& set KYTY_THREADCOUNT_CPU_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,idle01& set ABTAG=%ABTAG%_ab-idle01)
for %%a in (%*) do if /i "%%a"=="bufkeep" (set KYTY_BUFFER_KEEP=1& set AB=%AB%,bufkeep& set ABTAG=%ABTAG%_ab-bufkeep)
for %%a in (%*) do if /i "%%a"=="drawmemo" (set KYTY_DRAW_MEMO=1& set TAG=%TAG%_drawmemo)
for %%a in (%*) do if /i "%%a"=="drawmemoverify" (set KYTY_DRAW_MEMO=1& set KYTY_VERIFY_DRAW_MEMO=1& set TAG=%TAG%_drawmemoverify)
rem "rt01": BVH8 emitter optimizations (wide 16B loads, skip sort on empty hit, register-top stack) for 5f131363 + RT shaders.
for %%a in (%*) do if /i "%%a"=="rt01" (set KYTY_BVH8_WIDE_LOAD=1& set KYTY_BVH8_FAST_SORT=1& set KYTY_BVH8_FAST_STACK=1& set TAG=%TAG%_rt01)
rem barriers19 (cloud-19a, 2026-12-06): narrow global eAllCommands barriers in upscaler, upload/fill batch, tiler, and shader barriers.
rem "barriers19" = all 5 on for whole run; "barriers19ab" = all 5 in-fight A/B; individual A/B words: upscalerbar, uploadbar, tilerbar, shaderbar.
for %%a in (%*) do if /i "%%a"=="barriers19" (set KYTY_UPSCALER_BARRIER_NARROW=1& set KYTY_UPLOAD_BATCH_NARROW=1& set KYTY_FILL_BATCH_NARROW=1& set KYTY_TILER_BARRIER_NARROW=1& set KYTY_SHADER_BARRIER_NARROW=1& set TAG=%TAG%_barriers19)
for %%a in (%*) do if /i "%%a"=="barriers19ab" (set KYTY_UPSCALER_BARRIER_NARROW=1& set KYTY_UPSCALER_BARRIER_NARROW_OFF_FILE=%~dp0_ab_off.flag& set KYTY_UPLOAD_BATCH_NARROW=1& set KYTY_UPLOAD_BATCH_NARROW_OFF_FILE=%~dp0_ab_off.flag& set KYTY_FILL_BATCH_NARROW=1& set KYTY_FILL_BATCH_NARROW_OFF_FILE=%~dp0_ab_off.flag& set KYTY_TILER_BARRIER_NARROW=1& set KYTY_TILER_BARRIER_NARROW_OFF_FILE=%~dp0_ab_off.flag& set KYTY_SHADER_BARRIER_NARROW=1& set KYTY_SHADER_BARRIER_NARROW_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,barriers19& set ABTAG=%ABTAG%_ab-barriers19)
for %%a in (%*) do if /i "%%a"=="upscalerbar" (set KYTY_UPSCALER_BARRIER_NARROW=1& set KYTY_UPSCALER_BARRIER_NARROW_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,upscalerbar& set ABTAG=%ABTAG%_ab-upscalerbar)
for %%a in (%*) do if /i "%%a"=="uploadbar" (set KYTY_UPLOAD_BATCH_NARROW=1& set KYTY_UPLOAD_BATCH_NARROW_OFF_FILE=%~dp0_ab_off.flag& set KYTY_FILL_BATCH_NARROW=1& set KYTY_FILL_BATCH_NARROW_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,uploadbar& set ABTAG=%ABTAG%_ab-uploadbar)
for %%a in (%*) do if /i "%%a"=="tilerbar" (set KYTY_TILER_BARRIER_NARROW=1& set KYTY_TILER_BARRIER_NARROW_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,tilerbar& set ABTAG=%ABTAG%_ab-tilerbar)
for %%a in (%*) do if /i "%%a"=="shaderbar" (set KYTY_SHADER_BARRIER_NARROW=1& set KYTY_SHADER_BARRIER_NARROW_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,shaderbar& set ABTAG=%ABTAG%_ab-shaderbar)
rem cloud-21b in-fight A/B words (all default OFF; ab-toggle flips them every 10 s):
rem "tcbatch" = KYTY_THREADCOUNT_BATCH (chained thread-count dispatches launch back-to-back: 17x ba78160c / 32fe50a1);
rem "submit3000" = submit interval 3000 us against today's 1000 us; "uploadnarrow" = narrower image + single buffer upload barriers;
rem "asyncfix" = KYTY_ASYNC_QUEUE on 4 narrow shaders with the device-lost fix (riskiest, test last).
for %%a in (%*) do if /i "%%a"=="tcbatch" (set KYTY_THREADCOUNT_BATCH=1& set KYTY_THREADCOUNT_BATCH_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,tcbatch& set ABTAG=%ABTAG%_ab-tcbatch)
rem c22 (12-07): Gemini cloud-22's five command-thread cuts together, each with its own _OFF_FILE (blind A/B):
rem cross-buffer cache, RefreshShaders fast path, descriptor-set commit dedup, sampler group, stage-record MRU.
rem c22verify runs them with every KYTY_VERIFY_* check (slow; log lines: verify-diff=, 'verify:').
rem c22 leaves commit dedup out: the verify run 124727 skipped 0.1% of sets (overhead only).
for %%a in (%*) do if /i "%%a"=="c22" (set KYTY_CROSS_BUFFER_CACHE=1& set KYTY_CROSS_BUFFER_CACHE_OFF_FILE=%~dp0_ab_off.flag& set KYTY_REFRESH_FAST=1& set KYTY_REFRESH_FAST_OFF_FILE=%~dp0_ab_off.flag& set KYTY_SAMPLER_GROUP=1& set KYTY_SAMPLER_GROUP_OFF_FILE=%~dp0_ab_off.flag& set KYTY_STAGE_RECORD_FAST=1& set KYTY_STAGE_RECORD_FAST_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,c22& set ABTAG=%ABTAG%_ab-c22)
for %%a in (%*) do if /i "%%a"=="c22verify" (set KYTY_CROSS_BUFFER_CACHE=1& set KYTY_VERIFY_CROSS_BUFFER_CACHE=1& set KYTY_REFRESH_FAST=1& set KYTY_VERIFY_REFRESH_FAST=1& set KYTY_COMMIT_DEDUP=1& set KYTY_VERIFY_COMMIT_DEDUP=1& set KYTY_SAMPLER_GROUP=1& set KYTY_VERIFY_SAMPLER_GROUP=1& set KYTY_STAGE_RECORD_FAST=1& set KYTY_VERIFY_STAGE_RECORD_FAST=1& set TAG=%TAG%_c22verify)
rem c23 (12-07): Gemini cloud-23b's menu read-wait cuts, one _OFF_FILE each (blind A/B): Thread_Gpu reads whose
rem writer is submitted go to the readback queue (gpu-read-queue), defer-reads sites stay learned and wait in
rem slices (defer-reads-v2). c23verify adds graphics-queue deferral (_GFX) and the verify checks. 12-07 verify
rem run 141757: 0 mismatches; menu 30.7 -> ~35 fps, but fight gpu-gap ~3.3 -> ~7 ms/frame, so _GFX is split out.
for %%a in (%*) do if /i "%%a"=="c23" (set KYTY_GPU_READ_QUEUE=1& set KYTY_GPU_READ_QUEUE_OFF_FILE=%~dp0_ab_off.flag& set KYTY_DEFER_READS_V2=1& set KYTY_DEFER_READS_V2_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,c23& set ABTAG=%ABTAG%_ab-c23)
rem c23gfx: c23 on in both halves, the A/B toggles only the graphics-queue deferral (KYTY_DEFER_READS_V2_GFX).
for %%a in (%*) do if /i "%%a"=="c23gfx" (set KYTY_GPU_READ_QUEUE=1& set KYTY_DEFER_READS_V2=1& set KYTY_DEFER_READS_V2_GFX=1& set KYTY_DEFER_READS_V2_GFX_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,c23gfx& set ABTAG=%ABTAG%_ab-c23gfx)
for %%a in (%*) do if /i "%%a"=="c23verify" (set KYTY_GPU_READ_QUEUE=1& set KYTY_VERIFY_GPU_READ_QUEUE=1& set KYTY_DEFER_READS_V2=1& set KYTY_DEFER_READS_V2_GFX=1& set KYTY_VERIFY_DEFER_READS_V2=1& set TAG=%TAG%_c23verify)
rem capture: KYTY_FRAME_CAPTURE (cloud-25). F9 > Frame capture records the next 600 frames into
rem run\_captures\<date_time> for offline replay. 12-07
for %%a in (%*) do if /i "%%a"=="capture" (set KYTY_FRAME_CAPTURE=%~dp0_captures& set TAG=%TAG%_capture)
rem "tctrust" (use with tcbatch, or alone with KYTY_THREADCOUNT_BATCH=1 set): raw-address writers such as the
rem 17x ba78160c / 32fe50a1 chains are batched again (KYTY_THREADCOUNT_BATCH_TRUST_CHAIN, 2026-12-07).
for %%a in (%*) do if /i "%%a"=="tctrust" (set KYTY_THREADCOUNT_BATCH_TRUST_CHAIN=1& set TAG=%TAG%_tctrust)
for %%a in (%*) do if /i "%%a"=="submit3000" (set KYTY_SUBMIT_MIN_INTERVAL_US=3000& set KYTY_SUBMIT_MIN_INTERVAL_AB_OFF_US=1000& set AB=%AB%,submitdefer& set ABTAG=%ABTAG%_ab-submit3000)
for %%a in (%*) do if /i "%%a"=="uploadnarrow" (set KYTY_IMAGE_UPLOAD_NARROW=1& set KYTY_IMAGE_UPLOAD_NARROW_OFF_FILE=%~dp0_ab_off.flag& set KYTY_BUFFER_UPLOAD_NARROW=1& set KYTY_BUFFER_UPLOAD_NARROW_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,uploadnarrow& set ABTAG=%ABTAG%_ab-uploadnarrow)
for %%a in (%*) do if /i "%%a"=="asyncfix" (set KYTY_ASYNC_QUEUE=1& set KYTY_ASYNC_QUEUE_SHADERS=11699e14,db3e5243,2ef93a49,9030fc64& set KYTY_ASYNC_QUEUE_OFF_FILE=%~dp0_ab_off.flag& set AB=%AB%,asyncfix& set ABTAG=%ABTAG%_ab-asyncfix)
if defined AB (set KYTY_DEBUG_AB=%AB%& set KYTY_DEBUG_AB_OFF_FILE=%~dp0_ab_off.flag& set TAG=%TAG%%ABTAG%)
powershell -NoProfile -Command "(Get-Content -Raw 'portheon-patch.json').Replace('488D15AFBF9807','488D15%DISP%') | Set-Content -NoNewline -Encoding ascii '_perf-patch.json'"
if defined FULLSHADOWS python -I -c "import json; p = json.load(open('_perf-patch.json')); p['mods'] = [m for m in p['mods'] if not m['name'].startswith('Shadows quarter')]; json.dump(p, open('_perf-patch.json', 'w'), indent=1)"
rem "crowd": the audience back (PORTHEON's "No crowd 1-4" and "No crowd animation" patches left out).
set CROWD=
for %%a in (%*) do if /i "%%a"=="crowd" (set CROWD=1& set TAG=%TAG%_crowd)
if defined CROWD python -I -c "import json; p = json.load(open('_perf-patch.json')); p['mods'] = [m for m in p['mods'] if not m['name'].startswith('No crowd')]; json.dump(p, open('_perf-patch.json', 'w'), indent=1)"
rem "native1440": the game's own output at 2560x1440 instead of 1920x1080 (flip buffers, UI, final passes)
rem and the 3D at render scale 1.0 of it, no 1080p step (make_native1440.py; checks the eboot bytes first).
for %%a in (%*) do if /i "%%a"=="native1440" (python -I "%~dp0make_native1440.py" _perf-patch.json _perf-patch.json& set TAG=%TAG%_native1440)
rem Pro adds PORTHEON's DLSS patches (make_pro_patch.py): 19 temporal upsample, render scale 1.0,
rem upscaler available and the PSSR2 quality: ultraperf, perf (default, PORTHEON's automatic), balanced,
rem quality or dlaa.
set PROQ=perf
for %%a in (%*) do for %%q in (ultraperf balanced quality dlaa) do if /i "%%a"=="%%q" (set PROQ=%%q& set TAG=%TAG%_%%q)
if "%TRINITY%"=="1" python "%~dp0make_pro_patch.py" _perf-patch.json _perf-patch.json %PROQ%
if not "%TRINITY%"=="1" if defined BASEDLSS python "%~dp0make_pro_patch.py" _perf-patch.json _perf-patch.json %PROQ%
rem "careerlog": turn on the career logger cheat entry (lab\mods\logger; needs the logger build).
set CAREERLOG=
for %%a in (%*) do if /i "%%a"=="careerlog" (set CAREERLOG=1& set TAG=%TAG%_careerlog)
if defined CAREERLOG python -I "%~dp0..\lab\mods\logger\add_log_mod.py" _perf-patch.json _perf-patch.json --on
set KYTY_TRINITY_MODE=%TRINITY%
set KYTY_BDA_ZERO_PAGE=0
set KYTY_VIDEO_OUT_FHD=1
set KYTY_DEBUG_SKIP_SHADERS=f09e3f823e353e6f
rem "nohaze": no arena smoke/haze (pixel shader 182705637061a72f, soft particles into a 640x360 buffer;
rem found with Find-haze 2026-12-07). Draws with it are skipped, so other effects using it vanish too.
for %%a in (%*) do if /i "%%a"=="nohaze" (set KYTY_DEBUG_SKIP_SHADERS=%KYTY_DEBUG_SKIP_SHADERS%,182705637061a72f& set TAG=%TAG%_nohaze)
set KYTY_READBACK_QUEUE=1
set KYTY_UNMAP_SKIP_DRAIN=1
set KYTY_STAGING_DEVICE=1
if not defined KYTY_SUBMIT_MIN_INTERVAL_US set KYTY_SUBMIT_MIN_INTERVAL_US=1000
rem Per-shader GPU zones write a bottom-of-pipe timestamp at every shader change, and each one makes the
rem GPU finish all earlier work (Nsight 2026-12-05: SMs idle ~half the busy time). "nozones" (and
rem "nsight") leave them off: true fps, but no per-shader times in the log. "nsight" also stops the A/B flips
rem (the A/B features stay on, so the traced frames are all ON).
set KYTY_GPU_ZONES=1
for %%a in (%*) do if /i "%%a"=="nozones" (set KYTY_GPU_ZONES=& set TAG=%TAG%_nozones)
rem "tracy": start the built-in Tracy client (--profile) so tracy-capture.exe (lab, tracy-0.14.1) can connect on 127.0.0.1:8086.
set PROFILEARG=
for %%a in (%*) do if /i "%%a"=="tracy" (set PROFILEARG=--profile& set TAG=%TAG%_tracy)
for %%a in (%*) do if /i "%%a"=="nsight" (set KYTY_GPU_ZONES=& set KYTY_NSIGHT_LABELS=1& set AB=& if exist "%~dp0_ab_off.flag" del "%~dp0_ab_off.flag")
rem (11699e14 dumps off: its slow case was caught in 20261204_205951_perf_warps.log, buffer 9 nonzero.
rem Reading GPU-written buffers from the CPU drains the GPU: KYTY_DEBUG_DISPATCH_INPUTS_READBACK cost
rem a fight 50 -> 34 fps, 20261204_203454_perf_warps.log)
for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss"') do set STAMP=%%t
if defined AB start "" /b powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0ab-toggle.ps1" -Flag "%KYTY_DEBUG_AB_OFF_FILE%"
start "" /b nvidia-smi --query-gpu=timestamp,pstate,clocks.gr,clocks.mem,temperature.gpu,power.draw,enforced.power.limit,utilization.gpu,memory.used,clocks_event_reasons.active --format=csv -lms 2000 -f "_Logs\%STAMP%_perf_gpu.csv"
if exist "_Logs\%STAMP%_bg.stop" del "_Logs\%STAMP%_bg.stop" >nul 2>&1
start "" /b powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0bg-watch.ps1" -Out "_Logs\%STAMP%_perf_bg.csv" -StopFlag "_Logs\%STAMP%_bg.stop"
rem "nsight": the same fight under Nsight Graphics GPU Trace with the real-time shader profiler. Press F11
rem in a fight to trace 1 second (3 frames); traces go to _Nsight. No game log in this mode.
set NSIGHT=
for %%a in (%*) do if /i "%%a"=="nsight" set NSIGHT=1
if defined NSIGHT goto nsight
"%~dp0..\lab\gemini-return\cloud-26\kyty_emulator-c26.exe" --game "%UFC6_GAME%" --screen-width 2560 --screen-height 1440 --fullscreen --present-mode Mailbox --console-language 18 --user-name Player --redzone --hide-cursor --no-splash --dualsense-fix --perf-overlay true --gpu-timestamp-scale 100 --gpu-frames-ahead 1 --async-pipelines true --trophy-notifications false --game-patch "%~dp0_perf-patch.json" --vblank-frequency 120 --drain-stats 30 %PROFILEARG% > "_Logs\%STAMP%_perf%TAG%.log" 2>&1
type nul > "_Logs\%STAMP%_bg.stop"
taskkill /im nvidia-smi.exe /f >nul 2>&1
ping -n 2 127.0.0.1 >nul
del "_Logs\%STAMP%_bg.stop" >nul 2>&1
goto :eof

:nsight
set ENVLIST=
for /f "delims=" %%v in ('set KYTY_') do call set "ENVLIST=%%ENVLIST%%%%v; "
rem Each trace gets its own folder; the labelled export becomes _Logs\<stamp>_nsight_report.txt.
if not exist "%~dp0_Nsight\%STAMP%" mkdir "%~dp0_Nsight\%STAMP%"
"C:\Program Files\NVIDIA Corporation\Nsight Graphics 2026.4.1\host\windows-desktop-nomad-x64\ngfx.exe" --activity "GPU Trace Profiler" --output-dir "%~dp0_Nsight\%STAMP%" --no-timeout --exe "%~dp0kyty_emulator-merge.exe" --dir "%~dp0." --env "%ENVLIST%" --args "--game \"%UFC6_GAME%\" --screen-width 2560 --screen-height 1440 --fullscreen --present-mode Mailbox --console-language 18 --user-name Player --redzone --hide-cursor --no-splash --dualsense-fix --perf-overlay true --gpu-timestamp-scale 100 --gpu-frames-ahead 1 --async-pipelines true --trophy-notifications false --game-patch \"%~dp0_perf-patch.json\" --vblank-frequency 120" --start-after-hotkey --max-duration-ms 1000 --limit-to-frames 3 --real-time-shader-profiler --auto-export > "_Logs\%STAMP%_nsight%TAG%.log" 2>&1
type nul > "_Logs\%STAMP%_bg.stop"
taskkill /im nvidia-smi.exe /f >nul 2>&1
ping -n 2 127.0.0.1 >nul
del "_Logs\%STAMP%_bg.stop" >nul 2>&1
python "%~dp0nsight_report.py" "%~dp0_Nsight\%STAMP%" > "_Logs\%STAMP%_nsight_report.txt" 2>&1
