# `dispatchbench` Notes

## 1. Capture → Binding Mapping Rule

Derived from `lightbench.cpp`, `hairbench.cpp`, `clothbench.cpp`, `taabench.cpp`, `pcfbench.cpp`, and `morphbench.cpp`, KytyPS5's RDNA2-to-SPIR-V compute translator uses a fixed set-0 binding convention:

| Set 0 Binding | Vulkan Descriptor Type | Default Source in `dispatchbench` | Override |
| :--- | :--- | :--- | :--- |
| `0` (`[0..NB-1]`) | `STORAGE_BUFFER` | Capture dumps `<hash>_<n>_b<i>.bin`, placed at byte offset `off[i] = (pc[i / 4] >> (8 * (i % 4))) & 255` inside a zero-padded buffer of size `max(round4(off[i] + dump_bytes), 16)`. | `missing_buffers`, `apply_push_offsets` |
| `56` (`[0]`) | `UNIFORM_BUFFER` | 64 KiB (`65536` B) zero-padded mirror of capture buffer `0` (as in `hairbench`, `clothbench`, `taabench`, `morphbench`). | `ubo_source_buffer` (set to `11` for `0e9d8b7f`, global flags) or `binding_map["56"]` |
| `50` (`[0]`) | `STORAGE_BUFFER` | 64 KiB (`65536` B) GDS (Global Data Share) buffer, zero-initialized and restored before every run. | `gds_init` (`mode: "hair_tile_prefix"` or explicit `dwords`) |
| `3`, `4`, `10`, `24` | `SAMPLED_IMAGE` | Synthesized per config (`3` = 2D float, `4` = 2DArray float, `10` = 2D uint, `24` = depth/shadow). | `images[]` |
| `31`, `36` | `STORAGE_IMAGE` | Output images (`31` = 2D float, `36` = 2D uint), cleared to `clear_u32` before every run and read back for comparison. | `images[]` (`output: true`, `clear_u32`) |
| `49` (`[0..NS-1]`) | `SAMPLER` | Linear, clamp-to-edge, `maxLod = 16.0`. | `samplers[]` |
| Push constants (`0..127`) | `PushConstant` (32 × `uint32`) | Parsed from `push-words: cs <hash> #<n>: ...`. Bytes `0..NB-1` carry buffer alignment offsets `off[i]`. | `push_words`, `push_word_overrides`, `dirty_track_push_word` |

### Additional Conventions
- **Writable buffers:** Determined in precedence order: `written_buffers` in config → `written=1` flags in the `dispatch-inputs:` log block → all buffers if binding `0` lacks SPIR-V `NonWritable`. Every writable buffer, GDS, dirty bitmap, and output image is restored from clean host copies before each of the 4 verification runs (`A, A, B, B`) and before each timing iteration.
- **Indirect dispatch group counts:** Parsed from `dispatch-inputs:` (`groups=XxYxZ`), preferring `gpu=GxHxI` when present and non-zero (matching `lightbench.cpp`). Overridden by `--groups XxYxZ` on CLI or `"groups"` in config.
- **Dirty-track BDA table (`KYTY_GPU_DIRTY_TRACK`):** When `dirty_track_push_word` is set (e.g., `10` in `hairbench`, `21` in `clothbench`, `8` in `pcfbench`), `dispatchbench` allocates a `16 * NB`-byte device-addressable table and per-written-buffer bitmaps (`z = 256 * i`, `w = z + buf_bytes`, bitmap size `((w >> 7) + 1) * 4`), writes the 64-bit table address into `pc[word..word+1]`, zeroes bitmaps before each run, and compares bitmaps alongside buffer contents.

---

## 2. Config File Format (JSON)

Config files are standard JSON (strict RFC 8259; `//` comments are also accepted by the built-in parser). All fields are optional:

```json
{
  "log": "optional/path/to/dispatch_inputs.txt",
  "groups": [47360, 1, 1],
  "subgroup_size": 32,
  "require_full_subgroups": true,
  "seed": 5,
  "apply_push_offsets": true,
  "ubo_source_buffer": 11,
  "binding_map": { "56": 11 },
  "written_buffers": [],
  "dirty_track_push_word": -1,
  "gds_init": { "mode": "hair_tile_prefix", "dwords": { "0": 128 } },
  "push_words": ["0x00000000", "..."],
  "push_word_overrides": { "0": "0x00000020" },
  "missing_buffers": {
    "1": { "size_bytes": 25600000, "fill": "random_f32", "min": -0.05, "max": 0.05, "seed": 77 }
  },
  "images": [
    {
      "binding": 3,
      "index": 2,
      "width": 2560,
      "height": 1440,
      "layers": 1,
      "mips": 1,
      "array": false,
      "format": "rgba16f",
      "output": false,
      "fill": "material0_mostly",
      "min": 0.0,
      "max": 1.0,
      "mat0_prob": 0.85,
      "value": [0.0, 0.0, 0.0, 1.0],
      "clear_u32": "0x7fc0dead",
      "seed": -1
    }
  ],
  "samplers": [
    { "binding": 49, "index": 0, "filter": "linear", "address": "clamp", "compare": false, "max_lod": 16.0 }
  ],
  "buffer_compare": [
    {
      "buffer": 10,
      "mode": "sorted_multiset",
      "offset_dwords": 0,
      "count_dwords": 32768,
      "stride_dwords": 1,
      "from_push_offset": true,
      "counter_dwords": [0]
    }
  ],
  "tolerances": {
    "max_ulp": 3,
    "max_rel": 1e-6,
    "max_abs": 1e-6,
    "max_differing_fraction": 1.0,
    "nan_equal_nan": true,
    "allow_nondeterminism": false,
    "check_dirty_bitmaps": true,
    "max_print_diffs": 6
  }
}
```

- **Image matching:** An `images[]` entry without `"index"` sets the default for every element in that binding; entries with an explicit `"index"` override that specific array slot.
- **Supported image formats:** `rgba32f`, `rgba16f`, `rg32f`, `rg16f`, `r32f`, `r16f`, `rgba32ui`, `rg32ui`, `r32ui`, `rgba8_unorm`, `d16_unorm`, `d32f`.
- **Supported image fills:** `random`, `random_uint`, `constant`, `gradient`, `material0_mostly`, `zero`.
- **Supported buffer compare modes:** `exact`, `sorted_multiset`, `counters_only`, `ignore`.
- **Tolerance gating:** When all of `max_ulp`, `max_abs`, `max_rel` are `0`, bit-exact equality (modulo `nan_equal_nan`) is required. Otherwise, a finite float channel passes if `ulp <= max_ulp` (when `max_ulp > 0`) **and** `(abs <= max_abs || rel <= max_rel)` (when either is `> 0`). Non-finite mismatches always fail.

---

## 3. Verified vs. Guessed / Unverified

### Verified in this environment
- **SPIR-V binary reflection:** Compiled and executed `ParseSpirv` and `CheckAndMergeInterfaces` directly on `sample/shaders/0e9d8b7f_base_068230f5.spv` (SPIR-V 1.3) and `sample/shaders/0e9d8b7f_replacement.spv` (SPIR-V 1.6). Verified exact recovery of `LocalSize=(8,8,1)`, `push=128 B`, `BDA=no`, and all 7 bindings (`0[12] readonly`, `3[13] 2D f`, `4[3] 2DArray f`, `10[1] 2D u`, `31[2] 2D f`, `49[4]`, `56[1]`).
- **Capture log auto-discovery & parsing:** Verified `DiscoverCaptureLog` against `sample/dumps` + `sample/dispatch_inputs_0e9d8b7f_0.txt` using both full (`0e9d8b7fb18a29a8`) and 8-char (`0e9d8b7f`) hashes: resolves `groups=47360x1x1` (`gpu=` indirect count), `buffers=12`, all `written=0` flags, and all 32 push words (`pc[2] = 0x10000000` → `off[11] = 16`).
- **Config JSON parsing & C++20 compilation:** Validated `0e9d8b7f.json`, `2ef93a49.json`, and `11699e14.json` with both Python's `json.load` and `dispatchbench.cpp`'s built-in `JsonParser`. Compiled `dispatchbench.cpp` cleanly with `g++ -std=c++20 -O2 -Wall -Wextra` against stub Vulkan/Windows headers (zero errors).
- **RNG & texture synthesis parity:** `ToHalf`, `material0_mostly`, and `(binding, index)` iteration order match `lightbench.cpp` 1:1 for `seed=5`.

### Guessed / Unverified (no Windows `clang-cl` or RTX 3090 GPU in VM)
- **Live Vulkan execution & `clang-cl` build:** Not compiled with `clang-cl` against real `Vulkan-Headers` or executed on the RTX 3090. Check for any minor MSVC/clang-cl header quirks (e.g., `NOMINMAX` is defined before `<windows.h>`).
- **Live sample verdict:** Because no GPU is present, the live run on `0e9d8b7f` was not executed; `0e9d8b7f.json` mirrors `lightbench.cpp`'s exact inputs and sets `max_ulp=3, max_rel=1e-6, max_abs=1e-6` so the known 1–3 ULP / ~4e-7 max-rel result passes with exit code `0`.
- **Draft configs `2ef93a49.json` and `11699e14.json`:** Derived directly from `hairbench.cpp` and `clothbench.cpp` without their `.spv` or `.bin` dumps present in `sample/`. Note that `hairbench.cpp` has optional CLI modes (`big`, `flat`, `zero` depth, `groups=144` for persistent-WG timing); `2ef93a49.json` defaults to `groups=[1,1,1]` so `b10` compares cleanly as a sorted multiset, and you can pass `--groups 144x1x1` for full-grid timing.

---

## 4. Adding a New Shader in Under 10 Minutes

1. **Capture inputs** from a fight with:
   ```cmd
   set KYTY_DEBUG_DISPATCH_INPUTS=<16-hex hash>
   set KYTY_DEBUG_DISPATCH_INPUTS_READBACK=1
   set KYTY_DEBUG_DISPATCH_INPUTS_SAVE=1
   set KYTY_DEBUG_PUSH_DUMP=<16-hex hash>
   ```
   Save the stdout log (`dispatch-inputs:` + `push-words:`) next to `_dispatch_dumps\`.
2. **Run the interface check first** (no config needed yet):
   ```cmd
   dispatchbench a.spv b.spv _dispatch_dumps <hash> 0
   ```
   Read the `=== SPIR-V Interface Check ===` table printed at the top. It immediately lists every buffer, image, sampler, UBO, GDS, push-constant size, and any A/B mismatch.
3. **Create `configs/<hash8>.json`** (copy `0e9d8b7f.json` or `11699e14.json`):
   - If binding `56` (UBO) is present, check which capture buffer it mirrors (usually `0`; check the translation or `flattened:` if not `0`) and set `"ubo_source_buffer"`.
   - If any image bindings (`3`, `4`, `10`, `24`, `31`, `36`) appear, add their dimensions/formats/fills in `"images"`.
   - If any buffer is written via atomics/append lists, add a `"buffer_compare"` rule (`"sorted_multiset"` or `"counters_only"`).
   - If `KYTY_GPU_DIRTY_TRACK` is active (`BDA=yes`), set `"dirty_track_push_word"` to the push-word index holding the dirty-table pointer.
   - Set `"tolerances"` (`max_ulp: 0` for integer/exact shaders, or e.g. `max_ulp: 3, max_rel: 1e-6` for FMA/transcendental float shaders).
4. **Verify and benchmark:**
   ```cmd
   dispatchbench a.spv b.spv _dispatch_dumps <hash> 0 --config configs/<hash8>.json --runs 11
   ```
   Check `A vs A` and `B vs B` determinism, `A vs B` diffs, register/LDS stats, and `VERDICT: MATCH` (exit code `0`).

---

## 5. What It Would Take to Merge `bdabench` (BDA-Only Mode)

`dispatchbench` intentionally rejects shaders with bindings `51`/`52`/`54` (`bda_pagetable`, `fault_buffer`, `shader_data`) and keeps `bdabench` separate. Merging them later would require:
1. **Capture loader branch:** Detect `<hash>_<n>_{meta,in,out}.bin` (`BdaDumpHeader`, magic `'BDA1'`) instead of `_b<i>.bin` + text log, and read `dispatch_groups`, `shader_data[]`, and `page_vaddrs[]` from `_meta.bin`.
2. **Page-table VRAM setup (~780 MiB):** Allocate the 768 MiB `bda_pagetable` (binding 51, `100,663,296 + 1` uint64 BDA entries), 12 MiB `fault_buffer` (binding 52), a 16 KiB zero page, device-local guest page buffers (`page_count * 16384` B) with `VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT`, and `shader_data` (binding 54).
3. **Restore & comparison extension:** Restore the contiguous guest-page slab + clear `fault_buffer` before each run, compare post-dispatch pages across `A vs A`, `B vs B`, `A vs B`, and `A vs _out.bin` (live-game reference), and report any non-zero `fault_buffer` bits as unmapped-page misses.
4. **Config hooks:** Optional VA-region labels (e.g., `root_aabb`, `nodes`, `counters`) to break down page diffs by guest address range rather than binding index.
