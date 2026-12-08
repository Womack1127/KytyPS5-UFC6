# Haiku pass 1: subgroup-size scan of installed shaders (first pass, not final verdicts)

Scope: all installed shaders in inventory.txt with grpNU > 0, sgLane > 0 or sgSize > 0 (22 files, 12 shader groups).
Ground truth: `<repo>\lab\amd-audit\spvasm\<name>.spvasm` (line numbers below refer to these files unless marked "src").
Source references ("src") are to the GLSL files named in the brief, with line numbers in those files.
Method: read-only grep/Read. No program was run, nothing was built, kyty_emulator was not touched.

Caveats that matter for reading this report:
- Several GLSL sources do NOT match the installed binaries. The installed binaries are the truth here.
  - 0df40019 v2 source (study17) is a 64-thread WG with 2-slot vote arrays. Installed 0df40019 variants 40884c35, 5f2dc3e5, d126978d, 7f874426, 971c3938 are LocalSize 32 and have no gl_SubgroupID. Only e08333 (LocalSize 64) matches the v2 pattern.
  - 5f131363 r20a source (study20) uses dozens of subgroupBroadcastFirst calls. Installed 5f131363 has exactly 1 OpGroupNonUniformAny (line 3822). The installed build is an older or different revision.
  - 0e9d8b7f v2 source (study17) may differ from installed 068230f5 / ddafcd2e. Only the ops actually present in spvasm are reported.
- "Untraced" below means: the constant pattern is present at that line, but I did not trace its operand back to a lane value. These are listed so nothing is hidden, not because they are known to be lane math.
- Quad-local ops (QuadSwap, ShuffleXor 1/2/3, Shuffle with index id|3 or id^k) are not 32-lane logic on either AMD size. They are listed as P3 "shuffle" where the task pattern requires it.

---

## Per-shader results

### 1. 2ef93a49dbbed099_009629ed9e5522b1 and _b4d038fa2dd1fbbb (identical size 310888, same counts)
Source: `gemini-upload\rt-01-5f131363\example\2ef93a49dbbed099.comp` (LocalSize 256, one 16x16 tile). Matches spvasm on the lane math checked.
Tag: **LIKELY-32-ONLY**

- **P1 (ballot used as one 32-bit word): HIT, confirmed in spvasm.**
  - spvasm 3487-3488: `OpGroupNonUniformBallot` stored to `%line_ballot`. spvasm 3504: `OpAccessChain %line_ballot %uint_0` (the `.x` word only). 3506: `OpBitCount` of it.
  - spvasm 4187-4188: `OpGroupNonUniformBallot` stored to `%act_ballot`. spvasm 4195: `OpAccessChain %act_ballot %uint_0`. 4197: `OpBitCount`.
  - src 635-636: `sh_w64_a[wave_id] = bitCount(line_ballot.x);` (written only by lane32==0 of even warps). src 790: `sh_w64_a[warp_id] = bitCount(act_ballot.x);`.
  - The full vector is also used by BallotExclusiveBitCount (spvasm 3532-3533 and 4246-4247), so the `.x` read is a second, separate use. The per-warp count feeding the rank (src 640) is `.x` only.
- **P2 (32-lane arithmetic): HIT, confirmed.** The wave64 emulation is written around 32-lane warps.
  - spvasm 1265 (`lid >> 5`, warp_id) and 1268 (`lid & 31`, lane32). src 324-325.
  - spvasm 1274 (`lid >> 5`, opq_dw) and 1277-1278 (`1u << (lid & 31)`, opq_bit). src 327-328.
  - src 640: `(lane64 >= 32u) ? sh_w64_a[wave_id] : 0u` (spvasm 1281, 1292 compare against 32).
  - src 696-697: `bit_lo` / `bit_hi` split at 32 (`v11_exc < 32u`, `- 32u`). spvasm 3649 (`IEqual ... %uint_31`, lane32==31 branch for sh_w64_b) and the 32-compares at 3674, 3750, 3767, 3773, 4063-4081.
  - src 668-669: `if (lane32 == 31u) sh_w64_b[warp_id] = inc32;` (spvasm 3649 area).
- **P3 (subgroup-wide ops): HITs.** All feed shared memory, not a branch directly.
  - Ballot: spvasm 3487, 4187.
  - BallotBitCount ExclusiveScan: spvasm 3533, 4247 (rank / slot index written to memory).
  - IAdd InclusiveScan: spvasm 3646 (inc32, written to memory, src 669).
  - BitwiseOr Reduce: spvasm 3784, 3787 (or_lo32 / or_hi32 written to sh_w64_a/b, src 698-702).
- **P4 (shared memory, no barrier between cross-lane write and read): none found on the RAW path.** Each write (src 635, 671, 701-702, 790) is followed by a barrier (src 637, 673, 704, 792) before the cross-lane read.
  - **Hazard candidate (unsure):** reads of sh_w64_a at src 706-707 (after barrier 704) are followed by a new write to sh_w64_a at src 790 with no barrier in between (barriers at 704 and 792 only). This is a write-after-read race across warps, not a RAW one. Unsure whether src 706-790 is inside a loop that adds another barrier.
- **P5 (gl_SubgroupID / NumSubgroups as index): no builtin use.** The lid-derived indices `wave_id << 1` and `warp_id` (src 675-676, 706-707, 796-799) index 8-entry arrays. Same concern as P2.
- **Reason for the tag:** the code hard-codes two 32-lane warps per wave64. On AMD wave64, `.x` covers only lanes 0-31, so the count for the first half is wrong, and the lane64 >= 32 path adds that half's count again on top of the exclusive ballot count. It is correct only when the subgroup is 32 wide. Unsure about the exact subgroup-to-lid mapping on wave64, but the code reads as 32-only.

---

### 2. 049c677f85fc3962_88ace11db069117f and _ef2fa71e11564b37 (identical size 478237, same counts; ef2fa71e not grepped individually)
Source: `gemini-upload\cloud-21a-portability\example\049c677f85fc3962.comp` (LocalSize 8x8). Comments say "wave32 native"; the code does not depend on it.
Tag: **REVIEW**

- **P3 (subgroup-wide decisions):**
  - spvasm 6699 `OpGroupNonUniformAny %bool %uint_3 %4575` (presumed src 765, `while (pmask != 0u && subgroupAny(lane_active))`). It controls a loop per wave. The mapping is by order, not confirmed.
  - spvasm 7983 `OpGroupNonUniformAny %bool %uint_3 %5757` (presumed src 961, `if (subgroupAny(need_fallback))`). It controls the fallback branch.
  - Neither writes lane-indexed memory. Both are benign if the loop and branch are per-wave.
- **P2:** the `& 31` at spvasm 2616 and 2645 are `CB(108u) & 31u` and `CB(110u) & 31u` (src 190, 192): shift amounts from a constant buffer, not lanes. Not hits.
  - Untraced raw matches: spvasm 3815 (`& 32`), 6025, 6031, 9526 (`+ 31`).
- **P1, P4:** no ballots. No Workgroup variables, so no P4.
- **P5:** none.

### 3. c45d30e208a5eafb_128547312a785666 and _fb504491d8c17e4d (identical size 478237, same counts)
Source: `study16\c45d30e208a5eafb.comp` (same size and same wording as the 049c677f source).
Tag: **REVIEW**
- Same findings as 049c677f: spvasm 6699 and 7983 are Any (src 765, 961). Same untraced raw matches at 2616, 2645 (not lane, CB shift), 3815, 6025, 6031, 9526.

---

### 4. 0df40019f205c72d_40884c351ae83f22 (also 5f2dc3e57cf1bfca and d126978d492384df: same size 223274, same counts)
LocalSize 32x1x1 (one warp on NVIDIA). No source matching this build.
Tag: **REVIEW**

- **P3:**
  - All: spvasm 1242 (`%668`), 4533 (`%3442`), 4551 (`%3457`). Decision contexts not traced.
  - Any: spvasm 2500 (`%1761`).
  - BroadcastFirst: spvasm 4604 (value, no decision).
  - ShuffleXor 1 and 2 (intra-quad): spvasm 4650, 4653, 4661, 4664.
- **P2 (raw, not lane-derived per trace):**
  - spvasm 968 and 1029: `& 31` on `%425` / `%474` (untraced). Stored to `sh0` / `sh1`.
  - spvasm 2141: `(i << 3) & 24 & 31` shift (untraced).
  - spvasm 4969-4970: `1 << ((off >> 2) & 31)`, the dword bit mask of a bitset. Same pattern as src 51 in the v2 file. Not lane math.
  - `+ 32` at 990, 1396, 2083, 2621 (untraced).
- **P4:** Workgroup `%kc4` (decl 481). `OpControlBarrier` at 2625, Workgroup access at 2616 and 3570-3588. Not traced whether every cross-lane read of kc4 is past a barrier. Unsure.
- **P1, P5:** none.

### 5. 0df40019f205c72d_7f874426ae77106a (also 971c3938bb3b5a06: same size 212155)
LocalSize 32x1x1.
Tag: **REVIEW**
- **P3:**
  - All: spvasm 1174 (`%541`), 4465 (`%3318`), 4483 (`%3333`).
  - Any: spvasm 2432 (`%1637`).
  - BroadcastFirst: spvasm 4532 (`%3372`).
  - ShuffleXor 1 and 2 (intra-quad): spvasm 4578, 4581, 4589, 4592.
- **P4:** OpControlBarrier at 2557; OpMemoryBarrier at 4526 (scope 1). Shared-memory cross-lane reads not traced.
- **P2 / P1 / P5:** none found by the constant scan that is lane-derived. No gl_SubgroupID in this build.

### 6. 0df40019f205c72d_e08333ef06a4d2c1 (LocalSize 64x1x1, sgLane 1, ctlBar 5, wgVar 7)
Source family: study17 0df40019 v2 (same pattern: `s_vote_in / s_vote_lit / s_vote_out[gl_SubgroupID]`), but the installed version is not verified against it.
Tag: **REVIEW**

- **P5 (gl_SubgroupID as array index, size-2 arrays): HIT.**
  - spvasm 1057 (`OpLoad gl_SubgroupID`, `%585`) into `OpAccessChain %s_vote_in %585` at 1060.
  - spvasm 2096 (`%1484`) into `s_vote_lit` at 2099.
  - spvasm 3555 (`%2709`) into `s_vote_out` at 3557.
  - All three arrays are declared with 2 entries (`_arr_uint_uint_2`, decls near spvasm 408, 442, 491). Guards `gl_NumSubgroups` loaded at 1047, 2086, 3545.
  - Correct for AMD subgroup 32 (two slots) and 64 (one slot). It would overflow on 16-lane (Intel) with 4 subgroups.
- **P3:**
  - Any: spvasm 1045 (`%570`, `any_in`, written to memory) and 2084 (`%1474`, `any_lit`).
  - All: spvasm 3537 (`%2692`) and 3541 (`%2697`) (vote sites, decision contexts not traced).
  - ShuffleXor 1 and 2 (intra-quad): spvasm 3673, 3678.
- **P2 (untraced raw):** `& 31` at 832, 893, 1754; `+ 32` at 854; `& 31` at 3954 (`1 << ((off>>2)&31)`, bit mask, not lane).
- **P4:** vote writes (`gl_SubgroupInvocationID == 0` at 1052-1053, 2091-2092, 3550-3551) are followed by barriers at 1064, 2103, 3561. Read order looked correct, not traced in full.

---

### 7. 0e9d8b7fb18a29a8_068230f57b9efae3 (LocalSize 8x8, sgLane 1, ctlBar 0, wgVar 0)
Source: study17 0e9d8b7f v2 (not verified against this build).
Tag: **REVIEW**

- **P3:**
  - Shuffle: spvasm 3305 (`OpGroupNonUniformShuffle %2067 %2070`), index `%2070 = gl_SubgroupInvocationID | 3` (loads at 3303, OR at 3304). Quad broadcast of lane 3 (intra-quad), value written to `sh_word`. Intra-quad, not 32-lane math.
  - Any: spvasm 4394 (`%3045`, `lane_active`, inside a `mask != 0` branch at 4388-4392). Controls a value written to memory.
  - Any: spvasm 5765 (`%4337`). Context not traced. Unsure.
- **P2 (untraced raw):** `& 31` at 2343, 2360; `& 32` at 3503, 6077; `+ 31` at 4034, 4040, 6130, 7614; `+ 32` at 4159, 4971, 5610. Not traced to lanes.
- **P4:** no Workgroup variables, N/A. **P5:** none.

### 8. 0e9d8b7fb18a29a8_ddafcd2ef557ad98 (LocalSize 8x8, ctlBar 4, wgVar 2: s_buf[2][48], s_vote[2][2])
Tag: **REVIEW**

- **P5: HIT.** spvasm 4821-4822 (`gl_NumSubgroups > 1` guard), 4838 (`OpLoad gl_SubgroupID` = `%3498`), 4841 (`OpAccessChain %s_vote %3496 %3498`). `s_vote` is `[2][2]`, so the subgroup index is limited to 2. Same AMD-safe / Intel-unsafe reasoning as item 6.
- **P3:**
  - Any: spvasm 3476 (`%3475 lane_active`, result stored to `sa`, then written to `s_vote` at 4841 by lane 0 after the 4832-4833 `gl_SubgroupInvocationID == 0` check). Value to memory.
  - Any: spvasm 4878 (`%3517`). Context not traced. Unsure.
  - Shuffle: spvasm 5304 (`%3910`, index `%3909`). Index not traced. Unsure.
- **P2 (lane-based split by gl_LocalInvocationIndex, untraced whether lane-group related):** `local_idx >= 16 && < 32` at 3815-3819; `local_idx >= 32` at 3847, 5224; `local_idx < 32` at 5187; `local_idx - 32` at 3860, 5237, 5246. Splits the WG at 32 by LocalInvocationIndex. Not subgroup-size math by itself, but it encodes a 2-warp assumption.
  - Untraced raw: `& 31` at 2338, 2355; `+ 31` at 7711; `& 32` at 5472, 6079 (L_flags, not lane).
- **P4:** barriers at 3480, 4845, 5051, 5268. Writes to s_vote at 4841 come after the lane-0 check and before barrier 4845. The reads that follow are after barrier 4845. Looks correct, not traced in full.

---

### 9. 5f131363b01fe111_44e10e982b9ce3e8 (and cc42294f210caceb: same size 424965, same counts)
LocalSize 8x4x1 (32 threads, one warp on NVIDIA). Source r20a does not match this build (see caveat).
Tag: **REVIEW**

- **P3:** Any at spvasm 3822 (`OpGroupNonUniformAny %bool %uint_3 %4372`). Decision context not traced. Unsure.
- **P2 (raw):**
  - Shared array `lds_bvh_stack[16][32]` (decl 1141, `_arr_uint_uint_32_uint_16`). Sized 32 = WG size (not lane count), indexed by `lid`. Fits one warp only because WG = 32.
  - `& 31` and `>> 5` at 6500-6503, 6622, 7002-7005, 9106-9114, 9194-9202, 9263-9267, 9294, 9332-9336, 9362. These look like fault/bitset page math (same as source r20a line 80 `fb[page >> 5u]` style). Not lane-derived in the sample I looked at. Untraced for all.
  - `& 31` at 211/304/584 (untraced).
- **P4:** no OpControlBarrier at all (ctlBar 0), one Workgroup variable. Cross-lane reads of the shared array not traced. On a 32-thread WG this is one wave, but it is formally a race without a barrier. Unsure.
- **P5:** none.

---

### 10. 46328ab47f62679d_5a589e04a2b2e20a (fragment, no source)
Tag: **CLEAN**

- **P3:** QuadSwap only, at spvasm 848, 851, 854 (`%uint_0`, `%uint_1`, `%uint_2`). Quad-local, so not subgroup-size dependent. Not counted as a hit.
- **P2 (raw):** `& 63` at spvasm 802 (`sliceIdx` from a float-to-int of a constant-buffer value, not lane). `& 31` (393) and `& 32` (515) are constant declarations only.
- **P1, P4, P5:** none (no ballot, no Workgroup, no SubgroupID).

### 11. 7646d6f07cfe5864_9dfc496105e01426 (fragment, no source)
Tag: **REVIEW**

- **P3 (subgroup-wide decisions):**
  - All: spvasm 4222 (`%3300`), 4362 (`%3427`), 4387 (`%3445`), 4433 (`%3485`). Inputs are `alive` / `!alive`, and each result controls an `OpSelectionMerge` branch (see 4220-4224, 4360-4364). Result depends on helper-lane membership. Unsure whether this is a size issue.
  - Any: spvasm 11270 (`%9521`). Not traced. Unsure.
  - Shuffle (intra-quad, index id^1 / id^3 / id^2): spvasm 4181 (`%3263`, index 4180), 4186 (`%3268`, index 4185), 4191 (`%3273`, index 4190). Loads of gl_SubgroupInvocationID at 4179, 4184, 4189.
- **P2:**
  - `>> 5` of subgroup-reduced values: spvasm 6117 (`%5210 = %5209 >> 5`, from UMax Reduce 6116), 6123 (`%5216` from UMin 6122), 11145 (from UMax 11144), 11151 (from UMin 11150). These are page-index bit positions, not lane counts. Unsure whether the reduced value depends on subgroup size (Reduce over a different membership).
  - `& 31` at 5038, 5042 (untraced). `& 63` at 4145 (`sz`, from a float-to-int, not lane). `32 - x` at 5082 (bit-field width, not lane). `& 32` at 6836, 7441, 7824, 9042 (flag bits). `+ 31` at 10638, 10644, 12191, 12197 (range check). `+ 32` at 10298, 10304, 10748, 10754, 12210, 12216, 12714, 12720, 17290 (untraced). `& 31` at 14477 with `>> 5` at 14474 and `1 << (page & 31)` at 14478 (fault-buffer bitmap, not lane).
- **P4, P5:** no barriers, no Workgroup variables, no SubgroupID.

### 12. 78f6d988020c9665_d590f933a30e68cd (LocalSize 8x8, sgLane 1)
Source: `study16\78f6d988020c9665.comp`.
Tag: **REVIEW**

- **P3:**
  - Shuffle: spvasm 4563 (`%2726`, index `%2725` from load 4561 and the `| 3` at src 541-542). Intra-quad broadcast of lane 3, value written to `sh_word`.
  - Any: spvasm 6054 (`%4088`), presumed src 717 (`while (mask != 0u && subgroupAny(lane_active))`), uniform loop control. Mapping by order, not confirmed.
  - Any: spvasm 7900 (`%5820`), presumed src 995 (`any_remaining_refl = subgroupAny(v109_rem != 0u)`), fallback path control.
- **P2 (untraced raw):** `& 31` at 3055, 3072, 3792; `& 32` at 4770, 5636, 6109; `+ 31` at 5543, 5549, 6220, 8061; `+ 32` at 5723, 6896, 7748. Source does not show lane math with these constants (src 518 `(ly << 3) + lx` only).
- **P4:** no Workgroup variables. **P5:** none.

### 13. 7defe0f5a1a5356a_4254ca6930a8eb68 (fragment, no source)
Tag: **REVIEW**

- **P3:** QuadSwap at spvasm 2236, 2239, 2242 (quad-local, not counted). Reduce ops (UMin 3612, UMax 3618, BitwiseOr 3717) are not in the P3 list. But their results feed window / bit indices (`>> 5` at 3613 and 3619, see below). The reduce covers the subgroup's active set, which differs between 32 and 64 wide. Unsure whether that matters.
- **P2:**
  - `>> 5` of reduce results: spvasm 3613 (`%2294 = %2293 >> 5`), 3619 (`%2300 = %2299 >> 5`).
  - `<< 5` / `+ 32` window math: spvasm 2313 (`wStart = page << 5`), 2316 (`wEnd = wStart + 32`), 3637, 3747, 4499 (`+ 32`). Bit-set window, not lane.
  - `& 31` at 3456, 3459 with `32 - sh` at 3461 (bit-field width, not lane).
  - `& 63` at 821 (`sliceIdx`, not lane).
  - `& 32` at 4202 (flag). `& 31` at 6689 (`(off>>2)&31` bit mask).
- **P4, P5:** no barriers, no Workgroup, no SubgroupID.

---

### 14. ba78160c39d50f77_36383440db0a8812 (LocalSize 64x1x1, sgLane 1, no barriers, no shared)
Source: `study5\ba78160c39d50f77.comp`. The source comments say "2 independent 32-wide warps"; the code handles both widths.
Tag: **REVIEW**

- **P1: not a hit as written.** The ballot is read through a helper that picks `.x` for id < 32 and `.y` for id >= 32 (src 91-96). Spvasm: ballot at 2012 (`%289`), and the id >= 32 compare at 2017 (`UGreaterThanEqual %295 %uint_32`). Both words are reached.
- **P2 (lane-based, handled both ways):** src 94 (`id >= 32u`) and `id & 28u` (word bit offset). Spvasm 2017 (compare with 32). Also `>> 6` at 2182, 3221, 4489, 4773, 4839 (untraced); `>> 5` at 1865, 4968 (untraced); `& 31` at 1868, 4972 (untraced); `<< 31` / `>> 31` at 2179, 2296 (untraced); `32 - x` at 4975 (untraced).
- **P3:**
  - Elect: spvasm 1036 (`%2648`, src 653 `if (subgroupElect())`, walk once per subgroup). Controls a branch. Per-subgroup count differs between 32 and 64 wide, but every lane is covered.
  - BroadcastFirst: spvasm 1054, 1057 (values, src 658).
  - Any: spvasm 1306, 1386, 1577, 3681, 3695, 3706 (src 392, 395, 397, 716, 739, 787). Loop and branch controls.
  - Shuffle / ShuffleXor (quad-level, xor 1 and 2, index `& ~3`): spvasm 2046-2091, 4353-4365.
- **P4:** no Workgroup variables. **P5:** none.

---

### 15. df673177243d1173_fc662df902ff9e05 (LocalSize 64x1x1, sgLane 1)
Source: `study16\df673177243d1173.comp` (matches the installed ballot/shared pattern).
Tag: **REVIEW**

- **P1: not a hit.** Ballot (spvasm 3214) is used only as a whole vector by BallotBitCount ExclusiveScan (3217) and Reduce (3220). No `.x` access.
- **P5: HIT.**
  - spvasm 3227 (`OpLoad gl_SubgroupID`, `%2283`) into `OpAccessChain %sh_sg_cnt %2283` at 3229. `sh_sg_cnt` is `_arr_uint_uint_2` (decl 823).
  - spvasm 3239 (`gl_NumSubgroups` load) guards the sum `sh_sg_cnt[0] + sh_sg_cnt[1]` (src 492).
  - spvasm 3324-3325 (`gl_SubgroupID != 0`) selects `sh_sg_cnt[0]` (src 508).
  - Correct for AMD subgroup 32 (two slots) and 64 (one slot). Overflows on 16-lane (Intel).
- **P3:** Ballot / BallotBitCount produce counts used for ray indices (src 483-508), not branches. Lane-0 write `if (gl_SubgroupInvocationID == 0)` at spvasm 3225-3226 (src 486-487). Not a subgroup op but a per-subgroup election.
- **P4:** sh_sg_cnt written by lane 0, OpControlBarrier at 3233 before the reads at 3239, and at 3318 before the reads at 3324. Looks correct, not traced in full.
- **P2 (untraced raw):** `& 31` at 3741 (`(off >> 2) & 31` bit mask, not lane). `+ 63` at 2268 (different function, untraced).

### 16. c45d30e208a5eafb (see item 3) and 049c677f (see item 2): done above.

---

### 17. 7defe0f5 and 46328ab4: done above.

---

## No subgroup ops (not analysed, per brief)
These inventory rows have grpNU = 0, sgLane = 0, sgSize = 0. They may use barriers or shared memory; not analysed.
11699e14_3679f835865e412a, 11699e14_86d23332551168ae, 1cbda4f8_bb97d69feca93b3e, 1df15270_3e75db420c6ba996, 37eda09a_55bb462e03c55ca7, 37eda09a_9ea8f8a987f491f9, 423a08a8_1d6ad07f1df3c7b4, 4b2e6b13_af94bb20eb57884e, 505c73f3_20dd3847233199e6, 5429ea1e_35a92ce6fe1e78e5, 5429ea1e_d203997696cedabb, 5a05e4de_105a612a196610f4, 5a05e4de_d9b11de1ba7a98af, 683ae5d7_8fbbba72ecb218ff, 80843122_df081ef72e01b18e, 8c58173e_4e02ed1593f23190, 9030fc64_d8e868a939ff1558, a31f7bf9_2c1c46fe91040a33, ade917ed_7b7d50eba623dbd9, bd01272b_39d051be9b8e7e9e, bf924ea0_baca45811eb1a895, ca552b5b_082ec96e4d8a9711, cc724e02_cb1ab98dca259836, ccad416e_f216c1f1fe27034d, e6869730_90c87e73b36c92b9, eb327e4a_74e88ec5d2d979e3, ec873fd1_793b863e591eed99, f30163c1_6dc88f8e851ce4ff, f390c8f7_223b911f1a241d92, fea7abc8_c074d85b0df61f95

---

## Summary

| Shader group | Files | Tag |
|---|---|---|
| 049c677f | 88ace11d, ef2fa71e | REVIEW |
| 0df40019 | 40884c35, 5f2dc3e5, d126978d, 7f874426, 971c3938, e08333 | REVIEW |
| 0e9d8b7f | 068230f5, ddafcd2e | REVIEW |
| 2ef93a49 | 009629ed, b4d038fa | LIKELY-32-ONLY |
| 46328ab4 | 5a589e04 | CLEAN |
| 5f131363 | 44e10e98, cc42294f | REVIEW |
| 7646d6f0 | 9dfc4961 | REVIEW |
| 78f6d988 | d590f933 | REVIEW |
| 7defe0f5 | 4254ca69 | REVIEW |
| ba78160c | 36383440 | REVIEW |
| c45d30e2 | 12854731, fb504491 | REVIEW |
| df673177 | fc662df9 | REVIEW |

Notes for the reader:
- The one LIKELY-32-ONLY (2ef93a49) is the only shader where the code explicitly builds 32-lane warps and reads a single ballot word. It is a real wave64 risk, not just a suspicion.
- Several REVIEW tags (0df40019 e08333, 0e9d8b7f ddafcd2e, df673177) hard-code two subgroup slots. These are correct for AMD 32 and 64 but would overflow on Intel 16 or 8.
- Most raw `& 31` / `>> 5` / `+ 32` hits are bit-set or fault-page math, not lane math. Each is listed with its line number above; the ones not traced are marked untraced.
- Installed binaries differ from several GLSL sources (see caveats). The next pass should disassemble from the installed spvasm, not the source.
