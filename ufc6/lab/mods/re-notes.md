# UFC 6 career: reverse-engineering notes (static, eboot 01.006)

Date: 2026-12-05. Source: read-only static analysis of `<game>\eboot.bin` (never copied or changed).
Guest address = 0x900000000 + VA. Tools: `re-tools\` (fn.py = function summary, schema.py = DB schema dump,
binds.py = manager method bindings, tables.py = table names, rel.py = RELATIVE relocation map; they use the
trainer's `eb.py`/`dis.py` and dumpbin). Nothing here is confirmed at run time yet.

## 1. Architecture in one paragraph

Career runs as an in-process **CareerServer** (`CareerServer_Server`) made of managers: Schedule, Fight, SimFight,
Fighter, Presentation, Promotion, Popularity, Progression, Contract, Rivalry, Injury, Training, Longevity and others.
They talk through a **request/response** system (`RequestServer`, `FightRequest`, `UserFightOfferRequest`,
`*Response` fields). Managers and records live in a **typed database**: tables are looked up by name
(0x56C95C0 / 0x56C82B0), rows are `{vtbl, ..., table @+0x10, row @+0x18}`, a column handle comes from
0x56BD8E0(schema, index), ints are read with table->vtbl+0x108 and written with +0x150, record links with +0x130/+0x160.
Each manager registers its column names (`{index, name}` arrays via 0x56C9680). The highest indexes are **named
methods** bound to native handlers with 0x5BFCE00(mgr, index, fn). The UI talks to all of this through
**named RPC handlers** (`ufc:01.00.00:career:<name>`, 188 mapped in handlers.json). Their answers are key/value
objects (`EA::Types`): 0x56A30B0 creates one, 0x5A3D90 sets an int, 0x4684010 a string, 0x4676D20 a bool, and
**0x56A3490 sends it** (one hook point sees every answer).

## 2. Living fight cards (Mod 1): the world already exists

The career keeps a real UFC calendar. Tables: `UFCEvent`, `UFCEventFight`, `UFCEventFight[]` (a card),
`PendingUFCEventFight`, `UFCEventTypeInfo`, `FightResult`, `FighterFightHistory`, `FighterHistory`, `RivalryData`,
`RivalryFightResult`, `WeightClassRoster`, `CareerFighter`, `Scheduler` / `Appointment` / `Occurrence` / `RecurrenceRule`.
Event types: `ScheduleUFCEventsEvent`, `StartUFCYearEvent`, `AnnualAwardEvent`, `UFCEventInitializationEvent`,
`UserFightOfferEvent`, `GenerateFightCardEvent`, `FightRequestEvent`, `AdvanceEvent`, `SimulateFightsEvent`.

**ScheduleManager** (columns, full list in schema.json): `UFCEvents`, `CurrentUFCEvent`, `EventNumbers`, `Venues`,
`SimFightManager`, `SimulationState/Progress/StartTime/EndTime`, `HasTitleDefenseFight`, `HasShortNoticeFight`,
`GuaranteedRankedOpponent`, `FightOfferPriorityList`, `FightOfferFighterBlackList`, `LockedPowerRankPosition`,
`ChampionRivalFightersPrimary/Secondary`, and the response fields (section 4). Bound methods (registration 0x5CE5800):

| idx | method | handler -> work |
|---|---|---|
| 79 | CompleteEvent | 0x5CE5AB0 -> 0x5CC8C50 (also used by FightManager.CompleteFight/CompleteUFCEvent), 0x5CEDE10, 0x5CFB370 |
| 81 | GenerateFightCard | 0x5CE5B90 -> **0x5CF4360** (2040 instructions: matchmaking) |
| 82 | GenerateUserFightOffer | 0x5CE5C80 -> 0x5CEE670 (sends `SimulationEventType` / `SIMULATION_DONE` to the UI) |
| 83 | HasUserAcceptedFightOffer | 0x5CE5D50 |
| 84 | InitializeEvent | 0x5CE5DE0 -> 0x5CF9B10, 0x5CFA1D0 (`FightRequest`) |
| 85 | IsCurrentEventComplete | 0x5CE5E70 |
| 87 | ScheduleUFCEvents | 0x5CE5F00 -> 0x5CF6990 ("Start UFC Year", `HAPPY_NEW_YEAR`) |
| 88 | SequenceDebug | 0x5CE5F90 |

**FightManager** (registration 0x5CBEFE0): `PendingSimFights`, `PlayFightResponse`, `SimFightResponse`,
`AcceptFightOfferResponse`, `SecondsPerRound`, annual/fight-night awards. Methods: CompleteFight (50) 0x5CBF110
(-> 0x5CC87D0 `FightRequest`, 0x5CC8C50), CompleteUFCEvent (51) 0x5CBF1B0 (-> 0x5CC8C50),
DetermineAnnualFightNightAwards (53) 0x5CBF280, DetermineFightNightAwards (54) 0x5CBF310, GetFightAwards (55)
0x5CBF3F0, PostGenerateFightCard (57) 0x5CBF510 (-> 0x5CC89A0).

**SimFightManager** (registration 0x5C80E80): tuning `Striker_/Grappler_SigStrikesPerMinute(StdDev)`,
`TakedownsPer15`, `SubAttemptsPer15`. Method SimFight (16) **0x5CFD390** -> 0x5CC9DB0 (creates a `FightResult`
record) -> **0x5CFD800** (the statistical fight sim, 771 instructions).

**What this means:** U1 is answered: the cards exist in the DB (`UFCEvent` -> `UFCEventFight[]`). Skipping =
the game's own `SimFight` + `CompleteEvent`. Watching = the same `FightResult` path, filled from a real
fight instead of 0x5CFD800. U2 (where a result reaches records and rankings) = 0x5CC8C50 and what it calls
(0x5CC4360, 0x5CC8F90, 0x5CB7ED0, 0x5BFEDE0): **confirm at run time**. Column names of record tables
(`UFCEvent`, `UFCEventFight`, `FightResult`) were not in the eboot scan (they come from game data); they will be named
at run time.

## 3. Fight setup (U3) and post-fight (U4)

- `fight:setup-fight` 0x5C37FF0 publishes presentation variables (`DataCat_Career` + `Career_FightType`,
  `Career_IsTitleFight`, `Career_EventNumber`, `Career_EventDate`, `Career_UFCDebut`, `Career_FirstMainCardFight`,
  `Career_WonLastFight`, `Career_IsBMF`, ..., `DataCat_Game DIFFICULTY`, `Global_IsTitleFight`) through 0x5DF80A0, and
  calls 0x5C3A300 (pushes the response fields of section 4). `gym:setup-fight` 0x5C3A540 shares the helper.
- The match itself is configured through the `GAME_SETUP_DATA` bag and the named setup commands (registration
  0x5F33650, for example `SetCurrentPrimaryRefereeById` 0x5F3C980, `SetRandomReferees` 0x5F3CA20; the bag setters at
  0x6D10500.. write `PRIMARY_REFEREE_ID`, `USE_RANDOM_REFEREE`, `IS_AMATEURLEAGUE_MATCH`, ...).
- **Not yet found:** where corner 0 is marked human (the switch to CPU for "watch"), and what
  `fight:end-fight` 0x5D3ADB0 / `fight:post-fight` 0x5D3AEC0 apply to the user. Next static step, or read it from the
  run-time log.
- `fighter:update-global-database-fighters` 0x5D44420 reads `IS_GYM`, `IS_SPARRING`, `IS_INVITE_A_FIGHTER`,
  `IS_CASINO_FIGHT`, `OPPONENT_ID`: the game already has several "fight types that are not your record" (gym,
  sparring, invite, casino). A watched fight could be set up as one of those kinds.

## 4. Press conference and PR (Mod 2): the game already has the pieces

- **Effects without touching the DB:** `fighter:update-by-socialmedia-response` **0x5D4AE00** takes a key/value request
  and applies it with the game's own rules: `UPDATE_HYPE`, `UPDATE_FANS`, `UPDATE_CASH`, `UPDATE_FITNESS`,
  `UPDATE_WEEKLY_POINTS`, `EVOLUTION_POINTS`, `UPDATE_RELATIONSHIP` + `UPDATE_RELATIONSHIP_FIGHTER_ID`,
  `UPDATE_PROMOTER_RELATIONSHIP_UFC/WFA`, `GUARANTEE_FIGHT_OFFER_FIGHTER_ID`, `UPDATE_FIGHT_OFFER_BLACKLIST_FIGHTER_ID`,
  `FIGHT_OFFER_TREE_FIGHT_PRIORITY`, `ACCEPT_WEIGHT_CHANGE_UP/DOWN/STAY`, `SKIP_FIGHT`, `INJURY_ID`, `HEAL_ATTRIBUTE`,
  `ATTRIBUTE_ID_A/VALUE_A`, `EXTRA_BOOST`, costs (`CASH_/FITNESS_/HYPE_/WEEKLY_POINTS_/FANS_COST`), `GRANT_ACHIEVEMENT`.
  Our answer effects map 1:1 onto these keys. A **callout** answer can even guarantee the next fight offer against that
  fighter (`GUARANTEE_FIGHT_OFFER_FIGHTER_ID`).
- That handler calls **0x5D4C260**, which stores `TRAINING_RESPONSE_1/2`, **`PRESS_CONFERENCE_RESPONSE`** and
  `POST_FIGHT_RESPONSE` in ScheduleManager (columns 0x3E, 0x3F, **0x2E**, 0x2A; also 0x34 RivalState) and publishes
  `Career_PressConferenceResponse` etc. to the presentation system. 0x5C3A300 republishes them at every fight setup.
  So **the fight presentation and commentary can react to a press-conference answer**. Which values have recorded
  lines is unknown (game data).
- Conversations: `fighter:get-conversation-info` 0x5D4A140 returns `CONVERSATION_LIST` with `FIGHTER_ID` and `CONTEXT`
  (PresentationManager `ConversationList`, `ConversationFighterPool`, `DisplayedConversations`). This is the native
  choice screen for tier B.
- The 3D scene: `Career_CasinoPressConference` (PresentationManager column 38; code 0x5C6EDA0, 0x5C73F90) and the
  presentation strings `Global_PressConferenceState` / `Pres_PressConferenceType` / `PressConference_NIS_Trigger`
  (all in the presentation registration 0x60B5BC0; trigger also at 0x1E70E90). `PRESS_CONFERENCE` 0x5577D00.
  `DEBUG_SKIP_PRESSCONFERENCE` is read by `amateur:info-get` 0x5D36CE0. Next: what sets
  `Global_PressConferenceState` for a casino fight, and whether the same works for a normal fight.
- Hype: written through `UPDATE_HYPE` (above). PostFightInfoManager `FightHypeInfo`, ConnectionsManager
  `FightHypeModifier` / `FightHypeMinRank`, FightPredictionManager `FightHypeModifier`.

## 5. Other useful finds

- PresentationManager `AudioFlag_*` (about 35 commentary flags: `FirstTitleFight`, `UfcDebut`, `NextFightIsSuperfight`,
  `RetirementWarning`, contract-goal flags, ...), `RivalFighter(Id)`, `UnderdogFighterPool`, `BMFFighterPool`.
- ProgressionManager tiers (`Starter/Prospect/Contender/Champion/Legend/GOAT`, popularity thresholds, XP bonuses):
  levers for "a real ladder".
- FighterManager methods: `GetPhaseWinStreak` 0x5C9D260, `GetPhaseLoseStreak` 0x5C9D5B0, `GetLastFightRecord`
  0x5C9C290, `GetLastTitleFightDeservesRematch` 0x5C9C380, ... (registration 0x5C9B840), usable as context for questions.
- User fighter row (from earlier work): streak columns 0x1E (win) and 0x1B (lose) via 0x5C372C0.

## 6. What only a run-time log can settle (next step)

The plan for the logging session, with the hook list and the play script, is in `LOGGING-PLAN.md`.

1. Payload of every RPC (names and keys), across a career week, an event week and the user's fight: hook 0x56A3490
   (answers) and the request getters 0x17C59A0 / 0x17C5B50 / 0x17C3B70 (key reads).
2. Column names of `UFCEvent`, `UFCEventFight`, `FightResult` (read the schema objects at run time).
3. The call chain when an event completes (CompleteEvent -> SimFight -> 0x5CC8C50): proves U2.
4. Human/CPU slot at fight setup (U3) and what post-fight writes (U4).

How: a logging-only engine build (with the engine session's agreement) or a cheat-file code cave that writes into a
ring buffer read by a small outside reader. Either way: a copy of your save, one session you play.

## 7. Run-time log 1 (2026-12-05, `logs/career-20261205-193909.jsonl`)

**About this log:**

- It covers 10 minutes of career with markers 1–19, listed in `logs/career-20261205-193909.markers.md`. Markers 20 and 21 were stray key presses.
- No fight was played.
- Tools:
  - `logger/logread.py` reads the log.
  - `logger/_responses.txt` lists every response by section, handler and key set.
  - `logger/_requests.txt` lists requests, setters and hooked calls, in order and nested.

### How the UI talks to career

- Every call is a request with a `urn` string, for example `ufc:01.00.00:career:fighter:update-by-socialmedia-response`, plus keys, sent through `send`.
- The handler reads its keys with `req_get` (0x17C59A0) and answers with `new_resp`, then `set_*`, then `send`.
- So a mod can call any career RPC by its URN with the game's own request format. It doesn't need to reach game structures directly.
- The log names about 60 RPCs with their response keys (see `_responses.txt`). The ones that matter for the mod:
  - `contract:get` and `contract:get-goals`;
  - `contract:set-current-goal` (`CONTRACT_GOAL_ID`) and `contract:set-is-new-contract`;
  - `fight-offer-info:get` and `fight-offer-info:get-current-accepted`;
  - `fight:get-postfight-info`;
  - `training-camp:get-calendar-info`;
  - `simulation:get-state`;
  - `progression:get-status`;
  - `user:get-stats`;
  - `fighter:get-user` and `fighter:get-opponent`;
  - `promotions:get-user-fight-prediction`;
  - `frantk:requests:get` (pending requests, with title, expiry and resolved state);
  - `presentation-media:dialogue:get`, `dialogue:advance`, `history:get` and `content:get`.

### Contracts (markers 1–3)

- **The offer** is ready before the screen opens.
  - `contract:get` returns NUMBER_OF_FIGHTS, MAIN_EVENT_BONUS, PPV_BONUS, TYPE, PER_FIGHT_CASH, FIGHT_WON_CASH, FIGHTS_REMAINING and NEW_CONTRACT. This contract had 4 fights at 15000 and 15000, TYPE 3.
  - `contract:get-goals` lists the goals. Each has ID, STATUS, CASH_REWARD, POPULARITY_REWARD_PERCENT, DIFFICULTY, CATEGORY, the TITLE and DESCRIPTION text ids, PARAM1/2 with their types, LOCKED_CHAMPION/RANKED/LEAGUE and REQUIRED_LEAGUE.
- **The selection screen** makes no career calls.
- **Accepting** calls `contract:set-current-goal` (CONTRACT_GOAL_ID) and `contract:set-is-new-contract`, then queues the signing tweets and texts.
- **Ideas for the mod:**
  - more contract types and goals, through the same goal fields;
  - negotiation, by changing the `contract:get` values before the screen reads them.

### Text messages and tweets (markers 4–5, 14–18)

- **Templates:** posts and texts are text ids such as `TXT_TWTR_UFC_FIRST_UFC_CONTRACT_NEUTRAL_2789217`.
  - Each post has a handle, avatar, name, `self` and an id.
  - The message holds tokens the game fills in itself, for example `$UserFighter.BaseFighter.FirstName`, `$UserFighter.BaseFighter.SocialMediaHandle` and `$GM:Career.FighterManager...`.
  - Mod 2's question database can use the same tokens and get the game's own substitution.
- **Picking an answer:**
  1. It sends `report-player-decision-telemetry` with the choice keys.
  2. Then it sends `update-by-socialmedia-response`, which reads its effect keys in a fixed order:
     - SKIP_FIGHT, UPDATE_FIGHT_OFFER_BLACKLIST_FIGHTER_ID, UPDATE_RELATIONSHIP;
     - UPDATE_CASH, UPDATE_FITNESS, UPDATE_HYPE, UPDATE_WEEKLY_POINTS, UPDATE_FANS;
     - FREE_TRAINING_PARTNER_ID, UPDATE_PROMOTER_RELATIONSHIP_UFC and _WFA, ACCEPT_PENDING_CONTRACT;
     - GUARANTEE_FIGHT_OFFER_FIGHTER_ID, FIGHT_OFFER_TREE_FIGHT_PRIORITY;
     - ACCEPT_WEIGHT_CHANGE_UP, _DOWN and _STAY;
     - INJURY_ID, EXTRA_BOOST_CATEGORY_IDX;
     - ATTRIBUTE_ID_A/VALUE_A and ATTRIBUTE_ID_B/VALUE_B;
     - EVOLUTION_POINTS, UNLOCK_DRILL_ID, HEAL_ATTRIBUTE;
     - CASH_COST, FITNESS_COST, HYPE_COST, WEEKLY_POINTS_COST, FANS_COST.
  3. Then `store-response` (0x5D4C260) and `presentation-media:dialogue:advance` (DialogueKey).
- **Confirmed:** Mod 2 effects can go through this one RPC, as planned.
- **Not captured:** the values. The hook logs the key names only. The tweet answer did cost 1 weekly point: CURRENT_POINTS went from 7 to 6.

### Fight cards and the AI sim (U2, answered; markers 13–15)

The world runs in this order each week:

1. `GenerateFightCard` (0x5CF4360), then `PostGenerateFightCard` (0x5CC89A0).
2. `InitializeEvent` (0x5CF9B10). This **sims every fight on the card at once**: one `FightResult` (0x5CC9DB0) and one `StatSim` (0x5CFD800) per fight.
   - Each result posts a simulation event: `SimulationEventType` MAIN_EVENT_RESULT or TOP_FIFTEEN_EVENT_RESULT, FighterID, OtherFighterID, EventResultType 1–4, LeagueType, LeagueEventNumber, IsChampionFight, IsNewChampion, VenueID/LocID, WeightClass/LocID, Year, Month and DayOfMonth.
   - These set calls come from code just after 0x5CC4360. The tool's caller names are approximate.
3. At the end of the week, `CompleteEvent` (0x5CE5AB0) calls `Result.apply` (0x5CC8C50), which calls 0x5CC4360, 0x5CC8F90, 0x5CB7ED0 and 0x5BFEDE0 in that order.
4. Then `GenerateUserFightOffer` (it returned 0 here, since a fight was already accepted) and the next card.

**What this means for Mod 1:** a card's results already exist from the start of event week. To watch a fight live, the mod would:

1. read the card after `InitializeEvent`;
2. let the player watch that pairing as a CPU-vs-CPU fight;
3. write the real result over the simmed one before `CompleteEvent`, so the existing apply chain updates the rankings.

How the result is stored is the next static step: the `FightResult` output at the `rdi` of 0x5CC9DB0, and the `IsNewChampion` / EventResultType meanings.

### Other values seen

- **The fight offer** (`fight-offer-info:get`):
  - PER_FIGHT_CASH, FIGHT_WON_CASH;
  - CAN_DECLINE, DECLINE_LEFT, MAX_DECLINES;
  - FIGHT_TYPE, HYPE, HYPE_ID, HYPE_VALUE (13, "very low");
  - CAMP_LENGTH 5, SHORT_NOTICE;
  - IS_TITLE_FIGHT, IS_BMF, REMATCH_NUMBER, HAS_SUPER_FIGHT, HAS_MOVE_DOWN_WEIGHT_CLASS, TREE_FIGHT_PRIORITY_ID;
  - the venue and city, the date, event NUMBER 330, and the main event's names.
- **Popularity tiers** (`fight:get-postfight-info` LOWER_LIMIT): TUF finalist 0, up and comer 100000, contender 250000, superstar 500000, legend 1000000. Longevity runs up to 10000.
- **Camp hype bands** (`training-camp:get-calendar-info`): 80–100 pays 1500 cash and 125 fans, down to 0–19, which pays 0 cash and 25 fans. Weekly points are 7.

### Still open, and what the next run needs

- **U3 (the human/CPU corner)** and **U4 (post-fight writes):** need a played career fight plus the two short exhibition fights. Only gym setup ran this time.
- **Effect values in requests:** add a hook on the value getters 0x17C3B70 (int) and 0x17C3B50 (bool), mode `once`, with `ret`. This only needs the cheat file, not a rebuild.
- **The press conference:** none fired in this run. The casino press-conference functions only registered at startup.
- **R2 (column names):** the `column` hook and the table dumps are in the log but not yet matched to tables.
- **Size:** fixed for the next run. The three per-frame fight-offer polls are now `once`; they made 300k of the 400k lines in this log.
