# Career log: engine patch and tools

`..\logging.patch` adds read-only logging hooks to the main engine as a new kind of cheat-file entry. It does nothing unless an **enabled** mod in the cheat file has a `"log"` array, and the mod this folder ships has `"enabled": false`.

## Files the patch touches (all under `src\src\loader\`, CRLF)

| File | Change |
|------|--------|
| `gamePatch.cpp` | +49 lines. `LoadPlan` reads a mod's optional `log` array and `log_file`. A `memory` array is now optional. Each hook's bytes are checked like a write (same bytes in and out) and placed ahead of the real writes. After a successful apply, `ApplyPending` calls `ModLog::Install`, and `Clear()` flushes the log. |
| `modLog.h` | new: the `Hook` struct, `Install`, `Flush` |
| `modLog.cpp` | new: the logger (JSON lines, buffered, flushed every second, 500 MB cap; F5 writes a marker, F6 pauses), the stub memory near the module, and installing each hook |
| `modLogStub.h` | new: the machine code for the entry stub, the return thunk and the `jmp rel32`. It has no other emulator includes, so `test_stub.cpp` runs exactly these bytes. |

The CMake glob (`loader/*.cpp`) picks up the new files, so the build files don't change. The test targets that compile the loader also get `modLog.cpp`.

## Apply and build (only when no game is running and the user has OK'd the build)

```
if tasklist | grep -qi kyty_emulator; then echo GAME-RUNNING; exit 1; fi
git -C <repo>/src apply <repo>/lab/mods/logging.patch
cmd /c <repo>\build.cmd
```

Back up `run\kyty_emulator-merge.exe` first (as `kyty_emulator-merge-before-logger.exe`).

## Turning it on for a run

`Play-perf.cmd` rebuilds `_perf-patch.json` on every start, so the mod is added there. The engine session added it as the launcher word `careerlog` (2026-12-05; the old copy is `Play-perf-before-careerlog.cmd`). The line runs:

```
python -I "%~dp0..\lab\mods\logger\add_log_mod.py" _perf-patch.json _perf-patch.json --on
```

the user runs `& <repo>\run\Play-perf.cmd 1440 fullshadows nozones careerlog`. The log goes to `lab\mods\logs\career-<date>-<time>.jsonl`. The engine log shows `ModLog: N of 46 hooks installed`.

## Tools here

- `gen_log_hooks.py` builds `career-log-mod.json` from its hook list.
  - It reads the eboot read-only, using the UFC6-Cheats `eb` and `dis` helpers.
  - For each hook it picks the function's first whole instructions, at least 5 bytes, and refuses instructions that can't be moved.
  - All 46 hooks move ordinary prologues, and none overlaps a PORTHEON patch.
- `add_log_mod.py <in> <out> [--on]` adds the mod to a cheat file. `--test` checks it.
- `test_stub.cpp` runs the stub bytes on hand-written functions and checks:
  - the arguments, including xmm0;
  - that the registers the logger clobbers are restored;
  - the return values through the thunk;
  - the stack alignment;
  - 100,000 repeated calls.
  - Build: `clang-cl /std:c++17 /O2 /Oy- /EHsc /I staged\src test_stub.cpp`. Result on 2026-12-05: ALL OK.
- `syntax_check.py <out.cmd>` writes a clang-cl `/Zs` check of the staged files, using the loader's flags from `build.ninja`. Both files passed.
- `stage_gamepatch.py <gamePatch.cpp> <out>` reapplies the `gamePatch.cpp` edit, in case the patch stops applying after other changes.
- `staged\src\loader\` holds the patched files the patch was made from.

## Not verified yet

- The full engine build and link.
- A real game run.

These limits are known:
- **Return hooks** assume the standard SysV calling convention. The game is built with clang, without cross-function register allocation.
- **Fibers:** a fiber switch inside a hooked function is handled by matching the stack slot.
- **Lost return address:** if a return address can't be found, the engine stops with `ModLog: ... return address is lost` rather than running on.
