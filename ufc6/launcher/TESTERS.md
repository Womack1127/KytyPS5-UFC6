**This is an untested test version.** It passes our automatic checks, but nobody has played the game on this exact version yet. It may crash or run worse than v1.3.6. If you just want to play, stay on v1.3.6.

Download the zip for your card: **UFC6-Kyty-v1.3.7-test5.zip** (NVIDIA) or **UFC6-Kyty-v1.3.7-test5-AMD.zip** (AMD).

**How to try it**
1. Extract it into a new folder. Do not copy it over your normal one.
2. Copy the `_SaveData` folder from your normal folder into the new one, so your real saves stay safe.
3. Start `UFC6-Launcher.exe` and play a few fights. The first start builds the shaders again and can stutter.

**From test 2, 3 or 4:** the launcher offers this one when you start it. **From test 1:** please download it yourself.

**New since test 4**
- **The game closed while starting with Low latency on:** one player with an RTX 4090 had this. *Low latency* started NVIDIA Reflex, and we found a fault in how the engine set Reflex up. Low latency now leaves Reflex out: it keeps the limit of 2 frames ahead, plus AMD Anti-Lag on AMD cards. NVIDIA frame generation still uses Reflex by itself. **If you had this crash, please try Low latency again.** To test Reflex with the corrected setup, put `KYTY_REFLEX=1` into `launcher-env.txt`. Nobody has tried that on an NVIDIA card yet.
- **Radeon RX 580, one diagonal line:** fixed. A player with that card confirmed it with a test file: menus and fights show the full picture. On that card FSR still closes the game, so leave *Upscaling / PS5 Pro mode* off there.
- **Multi-thread rendering, repeated draws:** when a drawing thread stopped early, some draws could run twice. That is closed. We found it with a test, not in the game.
- **Less waiting on the main graphics thread:** three locks that were taken for every draw are gone from it. This should help FPS in fights a little on every card; we could not measure it in the game from here. If something looks wrong that was fine in test 4, put `KYTY_LOCKED_HOT_PATH=1` into `launcher-env.txt` (that brings the old code back) and tell us.
- **Typing a name in career mode:** on two players' PCs the graphics card stopped answering when the *First name* field opened. The game now waits while the text keyboard is open. Not tried with the game yet, so **please tell us if it works.** If the game hangs at the keyboard, put `KYTY_KEYBOARD_PAUSES_GAME=0` into `launcher-env.txt`.
- **Controls page (new):** the launcher's sidebar has a *Controls* page. You can choose which key, mouse button or controller button presses which button of the PS5 pad. If you change nothing, everything stays as it was. Not tried with a real controller yet.
- **Crowd: Reduced:** it flickered on one RX 6800 XT. It now keeps everybody and only leaves out the crowd's motion step, so it saves less FPS than before. The old half crowd is still in the game's Esc menu as *Half (test)*.
- **NVIDIA frame generation:** the overlay is drawn twice per frame there and could overwrite its own data. Fixed. We found it by reading the code.
- **After a crash, cheats:** if the cheat *Unlock all gear, emotes and taunts* is on, the launcher now names it first (see Known problems).
- **Reports:** the GitHub form that *Report a problem* opens now fills in the line that says what failed, and the cheats that are on. Before, that line was often cut off.

**Known problems**
- **Cheat "Unlock all gear, emotes and taunts":** on one player's game 01.005 the game closed in menus, after fights and on loading screens while this cheat was on. With it off he had no crash. We don't know the cause yet. **If the game closes, turn this cheat off first.** If you can spare two crashes, see "The report that helps most" below.
- **Stretched shapes for a moment:** two players with an RTX 4090 see huge triangles for one frame on hard hits, or hair pulled into a long spike. The cause is not known. If you see it, please try *Multi-thread rendering* off, then back on with *Optimized shaders* off, and tell us whether one of them stops it.
- **AMD frame generation:** one player sees strong ghosting. If you see it, tell us where (fighters, crowd or HUD), your card and your screen's refresh rate.
- **Radeon RX 5000 cards:** no confirmed fix yet. Please send a report with the log.

**The paste that helps us most**
Play one fight with *Multi-thread rendering* on. Then click **Open log**, search for `fork-draws: forks=` and paste the **last three lines** that start with it, the last three that start with `fork-runs:`, and your CPU, into a GitHub report. These lines show how much of the drawing the extra threads take. That is where we are looking for more FPS.

**Controller lag: two new lines in the play log (for testers)**
Every 5 seconds the log now gets two lines, `latency:` and right below it `latency-order:`. The first one estimates the time from the game's reading of the controller until the picture is handed to Windows, in ms. It can be about one frame too low or too high. The second one says what the game waits for. That helps us find out how good the estimate is, so **please always send both**.
**What to paste:** start a fight and play for a minute. Then quit the game **in the middle of a round** (Esc, *Quit game*), so that no menu comes after it. Click **Open log**, search for the last `latency-order:` and paste the **last three pairs of lines**. In a fight, `draws` in the first line is usually around 4000. If it is far lower, the line is probably from a menu. Tell us your card and what these are set to: *Frame-rate cap*, *Low latency*, *Faster controller reading*, *Faster screen copy*, *Frame generation* and *VSync / Present mode*. To compare two settings, do this once with each and change nothing else.
- **Not in the number:** your controller's own delay, your screen's delay, and pictures that wait in Windows' queue (*Fifo*).
- **Faster screen copy:** its gain comes after the picture is handed over. The number cannot show it, so please do not turn the option off because of the number.
- **Mailbox and Immediate** give the same number, because they differ only after that point.
- **Frame generation:** please do not compare a line that has `fg` in it with a line without it. The real picture also has to wait for the made-up one, and the number does not show that.
- **Low latency on AMD:** Anti-Lag only works if the log says `AMD Anti-Lag: on`. Without that, the option only sets the limit of 2 frames, as on NVIDIA cards.

`KYTY_LATENCY_OVERLAY=1` in `launcher-env.txt` also shows the estimate in the overlay. `KYTY_LATENCY=0` turns all of it off.

**Graphics cards with 6 or 8 GB: what to paste (for testers)**
- Play two or three fights. Then click **Open log**, search for `card-memory:` and paste the **last three lines** that start with it, together with your card and your settings for resolution, upscaling and frame generation. These lines say, in MiB, what is on your card: what we *keep* of the game's pictures and buffers (we only throw things out when room gets short, so this is more than the game needs), and what our engine adds. `tight` means the card is short of room.
- If the game closed because memory was full, click **Report a problem** right after it. The form then has such a line in it already; please leave it there.

**The report that helps most after a crash**
1. After a crash, press PLAY. The launcher asks *"Start this one as a crash report run?"* Choose **Yes**. That run is slower and has Multi-thread rendering off; your settings stay as they are.
2. Make the crash happen again.
3. Click **Report a problem**. The form then names what the graphics card was doing when it stopped.

**New since v1.3.6 (already in test 4)**
- **Crashes right after fights and on loading screens (test 1 to 3):** the second drawing thread of *Multi-thread rendering* could read a draw command that the game had already replaced. Closed in test 4. One player with an RTX 4090 confirmed that fights no longer crash.
- **After a crash, the launcher says which setting to turn off:** one setting at a time. If it crashes again without that one, it names the next.
- **NVIDIA's DLSS and frame generation files install themselves:** *GET DLSS* on the Home page, or *Yes* when PLAY asks.
- **The game as one `.zar` file (experimental):** Settings > Advanced > *.zar file...*. Nobody has run UFC 6 itself from a .zar yet.
- **"The game closed by itself"** and **a game that Windows could not start:** the launcher now says what happened instead of showing only a code.
- **Start card:** the game shows a card with the credits for 5 seconds when it starts, and the Esc menu has a *Credits* row.
- **AMD FSR frame generation:** it crashed at the start on a player's RX 6700 XT. With the fix it runs for them.
- **DLSS, FSR and frame generation can no longer take the game down when they start:** the game goes on without them, and a note on the screen says so.
- **Frame generation:** the made-up frames used the motion of the wrong frame, and dragged menus, HUD and text along. Both are fixed for AMD FSR and NVIDIA. If menus look wrong, put `KYTY_FRAMEGEN_KEEP_UI=0` into `launcher-env.txt` and tell us whether that helps.
- **Freezes with Multi-thread rendering:** the two drawing threads could wait for each other forever. Now neither waits without a way out.
- **AMD cards, Mailbox:** where the driver offers AMD's newer mode (mainly RX 7000 and 9000 cards), Mailbox shows the newest finished picture without tearing. Older cards stay on VSync. The fallback is *Fifo* under Settings > Display.
- **A menu in the game with Quit game:** press **Esc**, or hold LB + RB and press Start on a controller.
- **Message for weak PCs:** if your PC is below what the game needs, PLAY says so once. You can still try it.
- **Sound:** a buzz from a sound that was played again and again, and a sound clock that ran a little off, are fixed.
- **Copies of the game without `param.json`** are recognized by their `eboot.bin`, and the launcher says so when you pick UFC 5 or another game.
- **Game versions 01.004 and 01.005:** PS5 Pro mode, the 3D resolution, other output sizes, 16 of 18 cheats and the Moves page now look for the game's code in your version.
- **Fixes from the original KytyPS5** (by nmzik and Senaxx). If something looks wrong that was fine in v1.3.6, try `KYTY_PICTURE_FIXES=0` in `launcher-env.txt`.
- **AMD:** some heavy shaders should run faster. **Intel CPUs with fast and slow cores:** the graphics threads stay on the fast ones.
- **Launcher:** new name and look (Womack Launcher). Crash messages say where to send the report.

**Good to know**
- It is a little slower than v1.3.6, because test versions are built without the speed profile. Please do not compare its FPS with v1.3.6.
- Your launcher settings are shared with your normal folder.
- To go back, start the launcher in your normal folder.

**Please tell us, also when everything works**
- Did the game freeze or crash? Where: menu, loading, during a fight, or right after it?
- **If it freezes, wait 20 seconds before you close it.** The log then notes where it is stuck.
- **If the game stutters in a fight, click *Report a problem* right after it.** The form then says how many long frames there were, and shows the three longest ones in play and what they were busy with. Loading screens are counted, but not shown.
- Which cheats were on?
- Are game speed, sound and controls normal?
- Your graphics card and your game version.
- On 01.004 or 01.005: please send a report even if all is fine. Its log shows what was found in your version.

**How to report**
1. Click **Report a problem** in the launcher right after it happens. It opens a report on GitHub (you need a free account) and makes a zip.
2. Drag the zip into the report.
3. The form fills in the end of the log by itself. If you can, also paste the last 40 lines of the file that ends in `_play.log` (it is in the zip). Your Windows, PC and player names are already taken out of that file.

Please report on [GitHub](https://github.com/Womack1127/KytyPS5-UFC6/issues), not only on Discord, so that nothing gets lost. To talk about it: [Dynasty Team Discord](https://discord.gg/dynasty-team-1471891718155669779).
