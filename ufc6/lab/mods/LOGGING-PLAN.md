# Run-time logging plan for the career expansion mod

Status: the engine change is written and tested outside the engine (`logging.patch`; see `logger\README.md`). Not applied, built or launched yet.

The logger goes into the **main engine exe as part of the cheat system**. It stays off unless its cheat entry is turned on. The engine session makes the engine change after the user's current shader test. I write the hook list and the log reader.

## What the log has to answer

Static RE (`re-notes.md`) leaves these questions, which only a running game can answer:

| # | Question | What settles it |
|---|----------|-----------------|
| R1 | What each career request sends and gets back (key/value pairs) | Every response logged as it is built, plus the request keys each handler reads |
| R2 | The column names and meanings of the UFCEvent, UFCEventFight and FightResult tables | Which table and column each career function reads or writes, matched to values in the log |
| U2 | How a fight result reaches the rankings (CompleteEvent → SimFight → 0x5CC8C50 → …) | Entry, arguments and return of each function in the chain, nested by thread |
| U3 | Which setup value marks a corner as human or CPU | Fight setup in a career fight compared with an exhibition CPU vs CPU fight |
| U4 | What the post-fight step writes | Responses and column writes between fight end and the return to the hub |
| U5 | Whether a fighter the game generated (not on the roster) can be loaded into a real fight | Fighter IDs at fight setup, then one targeted test later |
| P1 | What triggers the press conference, and with which inputs | The trigger 0x1E70E90 and the casino press conference functions as they run |

## How it fits the cheat system

The cheat loader (`src/src/loader/gamePatch.cpp`) already does most of the work:

- it reads a GoldHEN-style JSON file (`--game-patch`);
- it skips mods with `"enabled": false`;
- it checks each entry's `off` bytes against the game before patching;
- it allocates RWX code-cave pages near the module (`AllocateCave`);
- it applies the patches when the module loads (`ApplyPending`).

What's new is one optional array per mod, `"log"`, beside `"memory"`. Each item names one game function to hook and says what to record. A mod with a `log` array still needs `"memory": []`, because `LoadPlan` reads `mod["memory"]` without checking. Other GoldHEN tools ignore the unknown key.

```json
{
  "name": "Career log (research, read-only hooks)",
  "type": "checkbox",
  "enabled": false,
  "memory": [],
  "log_file": "<repo>/lab/mods/logs/career.jsonl",
  "log": [
    { "offset": "0x56A30B0", "off": "554889E553", "name": "new_resp", "args": "pp",  "mode": "resp_open" },
    { "offset": "0x5A3D90",  "off": "554889E54157", "name": "set_int", "args": "psi", "mode": "resp_set" },
    { "offset": "0x5CFD390", "off": "554889E54157", "name": "Sim.SimFight", "args": "pppp", "ret": true }
  ]
}
```

(`logger\career-log-mod.json` is the real file: 46 hooks, made by `logger\gen_log_hooks.py`.)

The fields:

- **`offset` / `off`:** the same meaning as in a `memory` entry. If `off` doesn't match, that one entry is skipped and the reason is printed. The rest of the cheat file still applies.
- **`off`:** the function's first whole instructions, at least 5 bytes, which get moved into the stub.
  - My generator picks it from the disassembly, so the moved instructions are at least 5 bytes long and contain no RIP-relative addressing.
  - The engine only copies the bytes. It does not need its own disassembler.
- **`args`:** one letter per argument register (rdi, rsi, rdx, rcx, r8, r9):
  - `i`: an int32; `q`: an int64;
  - `p`: a pointer, plus 0x40 bytes read from it;
  - `s`: a C string;
  - `S`: a C string if it reads as one, otherwise the pointer and 0x10 bytes;
  - `t`: a table pointer (its first 0x100 bytes are dumped the first time that table appears).
- **`ret`:** also log the return value (rax).
- **`mode`:**
  - *(empty)*: log every call.
  - `once`: log each distinct (caller, arguments) only once, with a running count.
  - `resp_open`, `resp_set` and `resp_send` group a response on a thread into one line:
    - `resp_open` opens the response on that thread.
    - `resp_set` adds one key/value to it. Setter calls outside an open response are ignored, so other uses of these shared setters cost almost nothing.
    - `resp_send` writes the whole response as one line, tagged with the handler that built it.

**Calling conventions, confirmed in `get-conversation-info` (0x5D4A140):**

- `new_resp(&out, service)`
- `set_int(resp, "KEY", int)`
- `set_str(resp, "KEY", value)`
- `send(service, ctx, resp)`

### What the engine session adds (one change, in the main exe)

1. **`LoadPlan`:** read `log` and `log_file`.
2. **Patching each hook:** when the cheat file is applied, each hook is patched like this:
   - the `off` bytes are copied into the cave, followed by a jump back;
   - a stub is written that saves the argument registers and calls one host function, `KYTY_SYSV_ABI void ModLog(uint32_t hook_id, uint64_t* regs)`;
   - the function start is replaced by a `jmp rel32` to that stub.
3. **The stub, in detail:**
   - It saves rdi, rsi, rdx, rcx, r8, r9, rax and xmm0–7, aligns the stack, and calls `ModLog`.
   - It then restores those registers and runs the moved bytes.
   - For hooks with `ret: true`, it first swaps the return address for a return thunk. The thunk logs rax and then jumps back to the saved address, which is kept on a small per-thread stack on the host side.
4. **`ModLog`:**
   - It formats one JSON line per call, under a mutex, using the `args` spec.
   - It reads guest memory directly, since guest addresses are ordinary pointers in the process.
   - It buffers its writes and flushes every second.
   - It stops logging at 500 MB.
   - Each line records the thread, the call depth on that thread, the caller's return address, the hook name, the arguments, and the return value where logged.
5. **Hotkeys:**
   - **F5** writes a marker line.
   - **F6** pauses and resumes logging. (F9 and F10 are already taken by the overlay and the flight recorder.)

   These could also be two buttons in the ImGui overlay instead.

**Cost when off:** none. With the mod disabled, or not in the cheat file at all, nothing is hooked and `ModLog` never runs.

The same hook-to-host-function path is what the career mod itself will use later. The mod would use the same `log`-style entries, but they'd call mod functions instead of only logging.

### How the entries get into the cheat file

The launcher builds one cheat file per run, and the engine takes only one `--game-patch`. So the log mod gets merged into the launcher's file, the same way `make_pro_patch.py` adds the DLSS patches. I write `lab\mods\logger\add_log_mod.py <in> <out>`. The engine session adds one line to `Play-perf.cmd` next to the existing `make_pro_patch.py` line. Something like:

```
python -I "%~dp0..\lab\mods\logger\add_log_mod.py" _perf-patch.json _perf-patch.json --on
```

Without the word `careerlog`, the launcher works exactly as today. the user's logging command:

```powershell
& <repo>\run\Play-perf.cmd 1440 fullshadows nozones careerlog
```

## Hook list (eboot VA; guest address = 0x900000000 + VA)

`gen_log_hooks.py` builds the `log` array from this list, reading each entry's `off` from the eboot (read-only).

**1. Responses and requests (R1, U4)**

| VA | Function | Mode, args |
|----|----------|------------|
| 0x56A30B0 | new response | resp_open |
| 0x5A3D90 | set int | resp_set; p, s, i |
| 0x4684010 | set string | resp_set; p, s, sp |
| 0x4676D20 | set bool | resp_set; p, s, i |
| 0x56A3490 | send | resp_send |
| 0x17C5B50 | request get_key | once; p, s; ret |
| 0x17C59A0, 0x17C3B70 | other request getters | once; p, s; ret |

**2. Database (R2, U4)**

| VA | Function | Mode, args |
|----|----------|------------|
| 0x56BD8E0 | column access (`esi` = column) | once; t, i |

**3. Living fight cards chain (U2)**

These are logged as p, p, p, p with ret, every call:

- **ScheduleManager:**
  - CompleteEvent 0x5CE5AB0
  - GenerateFightCard 0x5CE5B90 / 0x5CF4360
  - GenerateUserFightOffer 0x5CE5C80 / 0x5CEE670
  - HasUserAcceptedFightOffer 0x5CE5D50
  - InitializeEvent 0x5CE5DE0 / 0x5CF9B10 / 0x5CFA1D0
  - IsCurrentEventComplete 0x5CE5E70
  - ScheduleUFCEvents 0x5CE5F00 / 0x5CF6990
- **FightManager:**
  - CompleteFight 0x5CBF110 / 0x5CC87D0
  - CompleteUFCEvent 0x5CBF1B0
  - DetermineFightNightAwards 0x5CBF310
  - PostGenerateFightCard 0x5CBF510 / 0x5CC89A0
- **Result chain:** 0x5CC8C50, plus 0x5CC4360, 0x5CC8F90, 0x5CB7ED0, 0x5BFEDE0.
- **SimFightManager:** SimFight 0x5CFD390, FightResult 0x5CC9DB0, stat sim 0x5CFD800.

**4. Fight setup and post-fight (U3, U4, U5)**

- fight:setup-fight 0x5C37FF0 and 0x5C3A300
- gym:setup-fight 0x5C3A540
- update-global-database-fighters 0x5D44420
- DataCat publish 0x5DF80A0, args p, s, sp, so every `Career_*` variable is captured. GAME_SETUP_DATA keys come through the setter hooks.

**5. Press conference and PR (P1)**

- update-by-socialmedia-response 0x5D4AE00
- the response store 0x5D4C260
- get-conversation-info 0x5D4A140
- the press conference trigger 0x1E70E90
- the casino press conference 0x5C6EDA0 / 0x5C73F90
- the presentation registration 0x60B5BC0

That makes about 45 hooks.

## The play session (about 45 minutes, played by the user; I never launch anything)

**Before starting:**
- Back up the career save folder. The run plays real career weeks, and the game saves them.
- Make sure no other copy of the game is running.
- Start with `& <repo>\run\Play-perf.cmd 1440 fullshadows nozones careerlog`.
- Press F5 at each step marked ●.

1. ● Load the career at the hub. Open your division's rankings.
2. ● Advance one week with no fight. This covers the weekly tick and the background sims of the AI cards.
3. ● Open social media or conversations and pick one reply.
4. ● Accept a fight offer, and note the opponent.
5. ● Go through camp to fight week. If a press conference comes up, answer it normally.
6. ● Play the fight and finish it.
7. ● Let the post-fight screens run, return to the hub, and open the rankings again.
8. ● Advance one more week, so an AI card runs with your result in the rankings.
9. ● If the game offers to sim a career fight anywhere, sim one.
10. ● From the main menu, play two exhibition fights of about 30 s each, quitting each one. The first has **both corners set to CPU**; the second is human vs CPU. These are for the U3 comparison.
11. Quit normally, and tell me the log is done.

If a step can't be reached, skip it. The markers keep the log readable.

## After the session (my side)

- `logger\logread.py` groups the log by marker and handler, names callers from `handlers.json` and `re-notes.md`, and prints each response's keys and values.
- The results go into `re-notes.md`, closing R1, R2, U2–U4 and P1 where the log settles them. U5 then gets one targeted test.
- `press_questions.json` gets the real context sources.
- `FEASIBILITY.md` gets the firmed-up build plan.

## Safety

- The hooks only read. They never change arguments, return values or game memory.
- Each hook checks the original bytes first, and a mismatch skips only that hook.
- The logger is off by default. Without the word `careerlog`, the launcher's cheat file is unchanged, and nothing is hooked.
- If the logging slows the game, F6 pauses it. The worst case is a lower frame rate in this one session.
- Game files are read, never modified or copied. The log goes to `lab\mods\logs\`.
- Only one copy of the game ever runs. Before any build or bench, this guard runs: `if tasklist | grep -qi kyty_emulator; then echo GAME-RUNNING; exit 1; fi`.
- Nothing is built in `<repo>` without asking the user first.
- `run\kyty_emulator-merge.exe` is rebuilt by the engine session, at a time the user picks, and not during his current shader test.
- My new files go only under `lab\mods\` and never overwrite anything.

## Approvals needed

1. **Engine session (with the user's OK on timing):**
   - the `log` entry type in `gamePatch.cpp`;
   - the `ModLog` stub and the host function;
   - F5/F6;
   - the `careerlog` word in `Play-perf.cmd` (done).

   I'll hand over the exact spec, and `add_log_mod.py`, so they can test it on the cheat file.
2. **the user:** play the session above when it suits him.

## Effort

| Piece | Who | Effort |
|-------|-----|--------|
| Engine change (log entries, stub, ModLog, hotkeys) | engine session | about half a day |
| `gen_log_hooks.py`, `add_log_mod.py` (done) and `logread.py` | me | about half a day |
| Play session | the user | about 45 min |
| Reading the log and updating the notes | me | about half a day |
