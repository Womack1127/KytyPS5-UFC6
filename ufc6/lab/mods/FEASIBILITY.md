# UFC 6 career mods: feasibility and plan

Game: UFC 6, PPSA23566, version 01.006.000 (`<game>`), on our KytyPS5 fork.
Status: **research only. Nothing has been built, patched or run.** Every build step below waits for your OK.
Date: 2026-12-05.

**Scope (the user, 2026-12-05):** Mods 1 and 2 are parts of one **career expansion mod**: make UFC 6's career more realistic and fun, a real ladder climb. They share one foundation: the RE notes, the mod DLL, the overlay, the hooks and the career DB access.

**Static RE done (2026-12-05), see `re-notes.md`.** The main changes to this plan:
- **The world calendar already exists.** The career DB holds real future events with full cards (`UFCEvent` -> `UFCEventFight[]`), built by `GenerateFightCard` and resolved by `SimFightManager.SimFight` and `CompleteEvent`. So Mod 1 shows and steps through the game's own events; it doesn't invent its own.
- **The game applies PR effects with its own rules.** Hype, fans, cash, fitness, evolution points, relationship and guaranteed fight offers all go through one handler, `fighter:update-by-socialmedia-response`, so the mod writes no DB columns. The handler also stores a `PRESS_CONFERENCE_RESPONSE` that the fight presentation reads, so commentary can react to your answers.
- **What a run-time log still has to settle:** where corner 0 is marked human (for watching CPU vs CPU), what post-fight writes, and the result -> rankings chain.

## Short answer

| Mod | Verdict | Realistic first version |
|---|---|---|
| 1. Living fight cards | **Doable in two stages.** Browsing cards, skipping and simulating with the game's own sim: likely. Watching a real CPU-vs-CPU fight *from inside career* and feeding its result into the rankings: possible, but it is the hardest and least certain part. | Card browser in an emulator overlay. "Watch" first runs as a CPU-vs-CPU fight that the mod sets up and records. The result is written back into career. In-career watch comes later. |
| 2. PR / press conference | **Doable, high confidence for an overlay version.** Reusing the game's own choice screen: medium. Reusing the game's 3D press conference as the scene: medium (it is a match stage, not story-only; its recorded reporter voice can't read our generated questions). | Press conference in an emulator overlay (questions from the JSON database, effects written through career values we already know). Later it can feed the game's own conversation/promotion screens. |

The big unknowns are the same for both mods. We need to know how the career RPC handlers take their input and return their answer, where the world simulation applies a fight result, and whether the career world holds real future events. Answering them needs **static reverse engineering of `eboot.bin` (read-only)**, which needs your OK (see "Approvals needed").

## What I checked, and what it tells us

- **UFC 3 port (`E:\UFC3\...\native-port`) has no career code to borrow.** Its decomp covers rendering, lighting, blood and sweat. Career runs there as recompiled guest code, with no notes on the schedule, other cards or watch/skip. So it cannot be a code reference. I used your description as the spec. If you want to see how Undisputed 3's screens behave, the port's test driver could walk its career, but only if you say so (I did not launch it).
- **UFC 6 career is a set of named RPC handlers.** The trainer work already mapped 188 of them (`Documents\UFC6-Cheats-source\handlers.json`; each is registered next to a `"ufc:01.00.00:career:<name>"` string). This is the best news for both mods: the UI asks the game for data by name (`fightcard:get`, `power-rankings:get`, ...) and sends actions by name (`fight:sim-fight`, `fighter:update-by-socialmedia-response`, ...). One hook per handler gives a clean place to read state, change answers or add our own steps. Relevant ones (eboot VA; guest address = 0x900000000 + VA):

  | Area | Handlers (VA) |
  |---|---|
  | Time / world sim | `simulation:start` 0x5BE6B30, `simulation:get-state` 0x5BE69E0, `training-camp:complete-week` 0x5C63490, `training-camp:get-calendar-info` 0x5C60BE0, `fighter:update-global-database-fighters` 0x5D44420 |
  | Cards / rankings | `fightcard:get` 0x5D3D550, `power-rankings:get` 0x5D479F0, `power-rankings:get-weight-classes` 0x5D47A80, `fight-offer-info:get` 0x5D53DE0 |
  | Fight flow | `fight:setup-fight` 0x5C37FF0, `fight:pre-fight` 0x5D3AD70, `fight:get-fighters` 0x5D3AFC0, `fight:sim-fight` 0x5D3BE60, `fight:sim-fight-enabled` 0x5D3BF30, `fight:end-fight` 0x5D3ADB0, `fight:post-fight` 0x5D3AEC0, `fight:get-results` 0x5D3B210; other setups: `gym:setup-fight` 0x5C3A540, `sparring:setup-fight` 0x5C3C190 |
  | Press / PR context | `fighter:get-opponent` 0x5D3FE90, `fighter:get-rival` 0x5D400A0, `fighter:get-relationship` 0x5D4C6B0 / `set-relationship` 0x5D4C7D0, `fighter:get-winstreak` 0x5D4F510, `fighter:get-history` 0x5D4D310, `injury:get-current-injuries-and-treatments` 0x5D558C0, `user:get-stats` 0x5D47EB0 |
  | Existing choice/PR systems | `fighter:get-conversation-info` 0x5D4A140, `fighter:update-conversation-by-id` 0x5D3FDC0, `fighter:get-media-info` 0x5D4A950, `fighter:update-by-socialmedia-response` 0x5D4AE00, `fighter:update-relationship-by-socialmedia-response` 0x5D4C6A0, `promotions:get/complete/process` 0x5C3ECB0 / 0x5C41670 / 0x5C42310 (the trainer's "hype always 100" patch sits at 0x5C4211B, in this block), `story:set-state` 0x5C57F60, `fight:update-nis-info` 0x5D3D090 |

- **Career data is a database with typed rows.** Values are read via vtable +0x108 and written via +0x150; 0x56BD8E0 maps a column. The user row already has known columns: cash 0x30, fans 0x22, evolution points 0xA, fitness 0x32 (x100), longevity 0x18. The hype column is not mapped yet; its getter is patched by the trainer at 0x5C4211B, so it is close.
- **CPU vs CPU already works in the engine.** You run AI-vs-AI fights in Fight Now. So "watch" does not need new fight AI. It only needs the career fight setup to put the CPU in the user's slot and to send the result somewhere other than your record.
- **Game data is Frostbite** (`Data\Ps5\*.toc`, superbundles, `ui.toc`, `loc\*.toc`). There is no PS5 UFC 6 bundle tooling, and we don't touch game files. So "data replacement" means changing data in memory at run time, not editing files.

- **How a fight is configured (learned from the referee work, 2026-12-05).** A fight is set up through a named property bag `GAME_SETUP_DATA` (keys such as `USE_RANDOM_REFEREE`, `PRIMARY_REFEREE_ID`, `USE_RANDOM_VENUE`, `IS_AMATEURLEAGUE_MATCH`, `MAT_DAMAGE`, `VANUE_ATTENDANCE`, `NOA_DEFAULT_SETS`, `CLEAR_CURRENT_DEFAULTSETS`). Script commands are registered by name to member functions (registration 0x5F33650; for example `SetRandomReferees` -> 0x5F3CA20 and `SetCurrentPrimaryRefereeById` -> 0x5F3C980, resolved through the eboot's RELATIVE relocations). This is the most likely route for setting up a CPU-vs-CPU "watch" fight (U3). Menu RPCs `ufc:01.00.00:setup:*` and `fight-now:*` are registered the same way as the career ones. Their answers are typed property trees with plain string fields (the referee answer sets RefereeName / FIRST_NAME as raw strings). That makes injecting our own text into the native UI plausible. Referees: the random pick is at 0x5F233DF (`list[rand(n)]`), the by-id setter is at 0x5F2B3F0, and ids are column 7 of a game-data table (not in the eboot).

## Ways to reach the game (all exist today except the bridge)

1. **Cheat-file byte patches with code caves.** `src/src/loader/gamePatch.cpp` loads GoldHEN-style JSON (`id/version/process/mods[].memory[]`, `offset/off/on`). It checks the old bytes and gives non-zero writes outside the module RWX code-cave pages. The same mechanism carries PORTHEON's and the launcher's mods. Good for small hooks and flag checks. Bad for real logic.
2. **Outside process writing memory** (how UFC6-Cheats works): it suspends the game, checks the bytes, writes, and resumes. That was proven for cheats. It is clumsy for UI and timing.
3. **The emulator's ImGui system overlay** (`graphics/presentation/systemOverlay.cpp`, already used for trophies, settings and the on-screen keyboard). It can grab the controller while it is open, so the game does not see those presses. This is the natural place for a card browser and a press-conference screen, and it works in fullscreen with the pad.
4. **Host-call bridge (proposed, about 50 lines in `src`).** Guest code runs natively, and HLE functions are already called from it with `KYTY_SYSV_ABI` (`common/abi.h`). So a patched guest site can jump straight into a C++ mod function in the emulator process. It runs on the game's own thread and can read arguments, change return values and call guest functions safely. The mod itself would be a separate `ufc6mods.dll` loaded when `KYTY_MOD_DLL` is set. Then the engine session's `src` only gets the loader, the overlay callback and the bridge, and stays easy to merge.

**Recommendation:** use 3 + 4 with mod code in its own DLL, and use 1 only to install the hook sites. Don't build on 2 (the outside process).

## Mod 1: living fight cards

**Goal (your spec):** while you wait for your next fight, the other events happen. You can browse each card, skip a whole card or watch it, and inside a card watch or skip each fight. A watched fight is a real CPU-vs-CPU fight. Watched or simulated, the results reach the rankings the same way the game's own sim does it.

**Known:** where time advances (`training-camp:complete-week`, `simulation:start/get-state`), where cards and rankings are served (`fightcard:get`, `power-rankings:get`), and the full fight lifecycle as named handlers. **Unknown (needs static RE):**
- **U1:** does the world sim keep real future events with full cards (then we just show them), or does it only roll records and rankings week by week (then the mod builds cards itself from the roster and rankings: same division, nearby ranks, nobody injured or already booked, titles at the top)?
- **U2:** which function applies one fight result to records and rankings. We call it for every fight, watched or simulated, so rankings move exactly as in the game.
- **U3:** what `fight:setup-fight` needs (two fighter ids, venue, rounds, user slot), and where the slot-0 "human" flag is set. That flag is what we flip to CPU.
- **U4:** what `fight:end-fight` / `fight:post-fight` do to the *user* (record, money, injuries, damage, fight-offer state). For a watched fight these must be skipped, and the result sent to U2.
- **U5:** whether generated (non-roster) career fighters can load in a fight outside their own career fight (appearance data).

**Tiers:**
- **A, card browser + game sim (likely).** At each event week (hook `complete-week`), the overlay opens the week's card(s). Skip card = the game's own sim. Skip one fight = sim that fight. Results go through U2. Needs U1 + U2.
- **B, watch as a set-up fight (medium).** "Watch" queues the fight. The mod drives the game's own setup with both corners CPU, then catches end/post-fight (U4), keeps your career untouched and posts the real result through U2. The first build can do this from the Fight Now path, which takes no career state, so it is safer. Results are written back when you return to career. Needs U3 + U4 for Fight Now (simpler).
- **C, watch inside career (hardest).** Same, but launched from the career hub with a career-context return. Needs U3 + U4 for the career path and is where most surprises will be (post-fight screens, camp state, saves).

**Step plan:**
1. *(Approval)* Static RE of the handlers above, read-only, for U1-U4. It is light CPU, done while no fight test is running. Output: `lab/mods/re-notes.md` with signatures and the RPC payload format.
2. *(Approval, with the engine session)* A small `src` change in the main exe, as part of the cheat system: a cheat-file hook entry that calls host code (first used by the logger; see `LOGGING-PLAN.md`), the overlay draw callback, and loading `KYTY_MOD_DLL`. Everything is off unless its cheat entry is on, so your Daily and test runs stay the same. (the user, 2026-12-05: merged into the main exe rather than a separate one.)
3. A logging-only build: hook the career RPC entry and log every handler name and payload through a whole career week and one career fight. You play it once on a **copy of your save** (the same pattern as `Play-our-build.cmd`).
4. Tier A: card browser + game sim + U2 results. Check against the game's own power rankings after a few weeks.
5. Tier B: watch through the Fight Now path.
6. Tier C if B holds up.

**Risks:** save damage from wrong DB writes (always a save copy, writes only through the game's own setters, never raw columns); a watched fight changing your fighter (U4); generated fighters not loading (U5, fallback: sim only, marked in the browser); long event weeks if every fight is watched (a "watch main event only" default); code addresses only valid for 01.006 (every hook checks its bytes, like the trainer, and turns itself off on a mismatch); load time per watched fight (a full fight load each time).

## Mod 2: PR / press conference

**Goal:** a PR option in normal career that runs a press conference. The questions come from a large template database and depend on opponent, rankings, streak, last result, rivalry, injuries, weight cut and so on. You answer with multiple choices, and the answers change hype, fans, fitness, the opponent relationship and similar values.

**Known:** the context sources are all named handlers (opponent, rival, relationship, winstreak, history, injuries, stats, fight offer, camp fitness). Effects that already have a known write path are fans (0x22), cash (0x30), evolution points (0xA), fitness (0x32), longevity (0x18) and relationship (`fighter:set-relationship`). Hype goes through the promotions block (column still to map). UFC 6 already has choice systems (conversation, social-media responses, promotions) that change hype and relationships.

**Tiers:**
- **A, overlay press conference (high confidence).** The option appears in camp, once per fight camp, after the fight offer is accepted. The overlay shows 4-6 questions drawn from the database, you pick answers with the pad, and effects are applied through the known writes, capped per conference. Needs: the hype column, plus reading the context through the handlers.
- **B, the game's own UI (medium).** Answer `fighter:get-conversation-info` / the promotions listing with our generated question and answers, and catch `update-conversation-by-id` / `update-by-socialmedia-response` to apply our effects. That gives a native look. Needs the RPC payload format and a way to show text that is not in the loc tables (likely a raw-string path or a loc-lookup hook).
- **C, the game's own 3D press conference (medium, revised 2026-12-05).** A string search of the eboot shows it is not story-only. It is a stage of the match flow: `ENUM_MATCH_STATE_PRESS_CONFERENCE`, `STAGE_PRESS_CONFERENCE_MASTER`, `Pres_PressConferenceType`, per-corner belts `Pres_PressConference_P0_Belt` / `P1_Belt`, faceoff animations, `Pres_PressConferenceBrawl`, an Interviewer character type and NIS role, `Reporter00`, and `JOURNALIST_SENTENCE_TIMEREMAINING_SEC`. It starts and ends through ECS events (`PressConference_NIS_Trigger` / `_Finished`). Career already has `Career_CasinoPressConference` and `Career_PressConferenceResponse` / `PRESS_CONFERENCE_RESPONSE`, and there is a `DEBUG_SKIP_PRESSCONFERENCE` switch. So it likely takes the match's two fighter slots, not fixed story characters. Open points: (1) its trigger and the setup key that turns it on for a normal career fight; (2) the recorded reporter lines are fixed dialogue (`IMDialogueIdPh03_PressConference`), so they cannot speak our generated questions. The generated text goes in the overlay or the game's response UI, and the scene gives the room, camera, sound and faceoff. (3) `PRESS_CONFERENCE_RESPONSE` may already carry hype-type effects that we can hook.

**Voice: all lines are generated offline and shipped in the mod (the user, 2026-12-05).** The goal is the best quality we can get, with no live TTS in the game.
- **Model: picked by a blind A/B**, the same way as your look tests. We render the same 10 lines (calm question, hostile question, trash-talk answer, humble answer, a long fighter name) with each candidate. You pick by ear without knowing which model made which.
  - Already on this PC: OmniVoice (VoiceStudio, `E:\LocalTTS`; it sounded flat on emotion for A-Life Voices) and the reference voices in `E:\LocalTTS\refs`.
  - Already tried: Higgs TTS (you found it only slightly better, but 12.6 GB VRAM doesn't matter offline).
  - Plus one or two open models with emotion control, if you want to download them: IndexTTS2, Chatterbox, VibeVoice.
  - Use made-up voices only, no clones of real announcers or reporters.
- **Names are the one hard part.** Everything is generated ahead of time, so a line can only contain values we can list in advance:
  - **Allowed in spoken text:** the opponent's or last opponent's name (the game roster: one clip per fighter), rank (1-15, champion), streak (2-10), weeks out, weight class, injured body part, age, and pronouns (he/she, known from the division).
  - **Text only, not spoken:** dates and other free values.
  - **Fallback:** every question with a name also gets a no-name version ("your opponent"). Generated career fighters who aren't on the game roster use it.
  - **Pronunciation:** a spelling-to-sound table for fighter names, checked by ear.
- **Who speaks:** reporters (4-6 made-up voices, assigned to each question at random) say the questions. Your fighter says your answers, in a voice you pick from a few (like the game's own created-fighter voices). Answers use pronouns instead of names, so they multiply only by voice x 2, not by the roster.
- **Size (estimate for a 150-question database, about 300 roster fighters, names in about a third of the questions):**
  - about 15-20k clips, about 20 hours of audio;
  - about 0.5 GB as mono Opus;
  - generation time depends on the model we pick (one or two nights on the 3090).
- **Pipeline (later, after you approve the plan):**
  - `voice_manifest.py` expands the question database into every spoken line. Each line gets an id (a hash of text + voice + emotion tag).
  - A render script works through the missing ids, so it can resume after a stop.
  - A loudness and length check flags lines that are clipped, truncated or silent.
  - Everything is packed into `voices.pak` plus an index.
  - In the game, the mod DLL looks up a line by id and plays it through the emulator's audio output, over the press-conference room sound.

**Database:** `lab/mods/press_questions.json` (draft, 30 questions). Its format:
- `context`: the variables a question can use and test, each with its source handler. The draft marks the unverified ones.
- each question: `id`, `cat`, `when` (all conditions must hold; numeric `_min/_max`, booleans, `in` lists), `weight`, `cooldown` (conferences before it can come back), `pick` (`[min,max]` answers: 1 = single choice, >1 = multi-select), `q` (text with `{tokens}`, an array = random variant), `answers[]` each with `tone` and `text` plus `fx`.
- `fx` keys: `hype`, `fans` (percent), `cash`, `fitness` (camp fitness points), `evo` (evolution points), `rel` (opponent relationship, -2..+2), `rivalry` (bool: become rivals), `morale` (mod-only, saved by the mod: it shifts later question weights; it does not touch the fight). The total per conference is capped in `limits`.
- Picking: filter by `when`, drop questions on cooldown, weighted random without repeats, 1 opener + 3-5 more + 1 closer. Tone streaks also matter (say, three trash-talk answers in a row raise `rel` loss and add a "beef" follow-up).

**Step plan:** shares step 1 (RE: payload format, hype column) and step 2 (bridge + overlay) with Mod 1. Then: 3. read the context and print it in the overlay; 4. the press conference from JSON with effects on a save copy; check the values on the game's own screens; 5. grow the database (aim 150+); 6. tier B if you want the native look.

**Risks:** effects that the game recalculates every week (then apply them as a weekly change rather than a one-off write); new text with no loc entry (tier B only); balance (caps in `limits`).

## Approvals needed before any building

The next step is a logging session; it is planned in `LOGGING-PLAN.md`.

1. **Static reverse engineering of `eboot.bin`**, read-only and in place (never copied), at low priority, never while you are in a test fight. It answers U1-U5 and the payload format.
2. **A small change to `kyty-ufc6\src`** (mod-DLL loader, overlay callback, host-call bridge) in a separate engine exe. The engine session has to agree, because it is changing `src` now. Mod code itself lives in `lab\mods` / its own DLL.
3. **Runtime test sessions** with that separate engine on a **save copy**, only when you play them (I never start the game).
4. Order: Mod 2 tier A first (smallest, proves the bridge + overlay + DB writes), then Mod 1 tiers A -> B -> C? Or Mod 1 first because it is the priority (slower to first result).

## Rough effort (in Claude sessions, after approval)

RE notes 1-2 · bridge + overlay 1-2 · Mod 2 tier A 2 · Mod 1 tier A 2-3 · Mod 1 tier B 2-4 · Mod 1 tier C 3-6 (most uncertain) · Mod 2 tier B 2-3.
