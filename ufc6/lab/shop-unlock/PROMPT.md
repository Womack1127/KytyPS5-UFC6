# Task: unlock the UFC 6 shop items the user owns, for offline play on his PC

You are working on the user's Windows PC (Ryzen 7 7800X3D, RTX 3090). You have local file and shell access.
Work in `<repo>\lab\shop-unlock\` (this folder) unless a step says otherwise.

## Background
- the user plays the PS5 game **UFC 6** (PPSA23566, version 01.006.000) on PC through our fork of the KytyPS5 emulator (`<repo>`).
- The emulator can't reach EA's servers, so the in-game shop and everything bought there shows as locked.
- **the user has bought every item the shop offered up to 2026-11-10** on his PS5 account. He has bought nothing since. The goal is for his offline game on this PC to treat those items as owned.
- His purchases are most likely recorded on EA's servers, not on the disc or in the PS5 save, so there is nothing to "import". Instead: find how the game decides an item is owned, and make it say "owned" for the shop items.

## Scope and limits
- **Only items that were in the shop up to 2026-11-10.** If the game data shows which items were released when (a release date, a season, an offer id), use it to leave out anything later, and say how. If no such data exists, report the full list of shop items found and let the user confirm before you unlock them all.
- **Local only:** this must never reach the public release (`launcher\make_release.py`, `publish\`), the public repo export (`lab\seed\export_public.py`) or GitHub.
  - Note: the launcher's cheats (`launcher\cheats.json` → `gen_table.py` → `table.inc`) are compiled into `UFC6-Launcher.exe`, and that exe ships in the public release. So a shop unlock must **not** go into that table as is.
  - Propose a local-only way to switch it on, for example a separate patch file used only by the user's own run script, or a launcher entry that is compiled only into a local build. Let the user pick before you build anything.
- **Never contact or imitate EA's servers** (no fake server, no traffic redirection). Work only with the game's own code and data on this PC.

## What already exists (read these first)
- **Game dump (READ-ONLY, never modify, move or copy elsewhere):** `<game>`
  - `eboot.bin`: the game code (PS5 SELF). `Data\Ps5` (122 GB) and `Patch\Ps5` (35 GB): EA Frostbite data (`*.toc`, `superbundlelayout`, `loc\<lang>.toc` = text strings, `levels`).
- **Eboot tools** in `<repo>\launcher` (read-only use of the eboot):
  - `eb.py`: loads the eboot, maps VA ↔ file offset (`SEGS`), finds byte patterns.
  - `dis.py`: disassembles a range (`python -I dis.py <eboot> <va hex> <bytes> [grep]`, uses MSVC dumpbin).
  - `livescan.py`: read-only scan of the running game's memory for objects by vtable. It only reads; never write into the game process.
  - `gen_table.py`, `cheats.json`: how our existing cheats are built (eboot byte windows: offset, original bytes, patched bytes).
- **Working examples of unlock patches**, from PORTHEON's patch file (`<repo>\run\portheon-patch.json`, mods "Unlock all fighters" and "Unlock all skins 1-3"):
  - "Unlock all fighters" at offset `0x5F0A3A0` makes a function return 1 (`B801000000C3`).
  - The skin patches zero a flag (`31D2`) before a call.
  - The shop's ownership check is likely a similar function nearby or of the same shape. Start your search from these.
- The emulator, engine and launcher sources are in `<repo>\src` and `\launcher`. The handoff log is `<repo>\lab\HANDOFF.md`: read its last sections for the current state, and add your own notes at the end. It uses CRLF line endings.

## Steps
1. **Find the shop's item data.**
   - Look in the eboot and in `loc\en.toc` for strings and tables tied to the shop: offers, catalog, store, entitlement, inventory, owned, vanity, gear, emote, UFC Points, and so on.
   - Work out how shop items are identified (ids, names) and whether release dates or seasons are stored.
   - Frostbite's PS5 archive format is not well documented. Parse only what you need, read-only, with your own small scripts.
2. **Find the ownership check:** the code that decides "this item is owned" or "this item is locked, buy it in the store". Use strings, cross-references and the PORTHEON unlock patches as anchors. Explain it in plain words with the addresses.
3. **Report to the user before building anything:**
   - what you found (item count by category, whether a date cutoff is possible);
   - the smallest patch that would mark those items owned;
   - the local-only way to turn it on.
4. **After the user's OK, build it:**
   - back up every file you change (`<name>.before-shopunlock`);
   - keep the patch as an eboot byte window like the existing cheats, generated from the eboot by a script, never typed by hand.
5. **Test with the user:** give him the exact command, the in-game steps (which menus to open, which items should now be unlocked) and what a good and a bad result look like.

## Hard rules
- **Never start, close or kill the game (`kyty_emulator*` processes). the user runs every game test.** Guard any build so it stops at once if the game is running: `tasklist | findstr /i kyty_` must come back empty.
- Game files and PORTHEON files are read-only.
- Use `python -I` for every Python script. Write scripts as files, not inline heredocs (bash mangles backslashes). Keep CRLF files CRLF, and never run `sed -i` on them.
- Don't touch the user's daily scripts (`run\Play-perf.cmd`, `run\kyty_emulator.exe`, `run\kyty_emulator-merge.exe`) or his Desktop launcher without his explicit OK.
- Free tools only. If you need to download a tool, ask the user first, and put each download in its own new folder.
- Keep personal info (name, user paths, PC name, email) out of anything that leaves this PC.
- Don't commit, push or publish anything.
- Report what you actually found and tested. If something is a guess, say so.
