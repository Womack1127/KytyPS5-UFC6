**This is an untested test version.** It passes our automatic checks, but nobody has played the game on this exact version yet. It may crash or run worse than v1.3.6. If you just want to play, stay on v1.3.6.

Download the zip for your card: **UFC6-Kyty-v1.3.7-test6.zip** (NVIDIA) or **UFC6-Kyty-v1.3.7-test6-AMD.zip** (AMD).

**How to try it**
1. Extract it into a new folder. Do not copy it over your normal one.
2. Copy the `_SaveData` folder from your normal folder into the new one, so your real saves stay safe.
3. Start `UFC6-Launcher.exe` and play a few fights. The first start builds the shaders again and can stutter.

**From test 2, 3, 4 or 5:** the launcher offers this one when you start it. **From test 1:** please download it yourself.

**What this version is for**
Most of what is new here measures things. The log now says where time, lag and graphics memory go, so that your report tells us what to fix. Nothing in this list was tried in the game, so **your log lines are the test.** "What to paste" below says which lines help.

**New since test 5**
- **Stretched shapes and hair spikes (not fixed yet, but now measured):** some players see huge triangles for a frame, or hair pulled into a long spike. We found two things that could cause it. One is closed on NVIDIA cards (the order of two steps of the frame). For the other, every log now counts how often it happens on your PC, and three switches try the fix. See "What to paste", point 1. **If you see these shapes, that paste is the most useful thing you can send.**
- **A full graphics card says so:** when the card's memory is full, the game now ends with that reason, and the launcher tells you what to turn down. Before, it closed with "failed to create image" and nothing else.
- **Graphics memory in the log:** every 30 seconds a `card-memory:` line says what is on your card and how much of it our engine adds. For 6 and 8 GB cards, see "What to paste", point 4.
- **Upscaler without PS5 Pro mode (new option, off, experimental):** the last row under Settings > Graphics. DLSS or FSR still makes the big picture, but the game leaves out the PS5 Pro extras such as ray-traced shadows. It can only help if your graphics card is the limit. **Nobody has measured a gain, and its only test so far, on 6 December, ended in a crash.** Choose DLSS or FSR in *Upscaling / PS5 Pro mode* first. It also looks for the game's code on 01.004 and 01.005; if it does not find it, PS5 Pro mode stays on, and Home says so after the game (*Last start: ...*). On those versions there is a small chance that it picks the wrong code and the game closes; turning the option off cures that. See "What to paste", point 6.
- **Stutter in the report:** a frame that takes 50 ms or more now gets a short `hitch:` line that says what it waited for. **Report a problem** carries the three longest frames of your fights in a field of its own. If the game stutters in a fight, click it right after.
- **Controller lag as a number (for testers):** two lines every 5 seconds, `latency:` and `latency-order:`. See "What to paste", point 3.
- **Windows:** test versions ask Windows not to save power on the game and to keep its timers exact. One line at the top of the log, `windows-sched:`, says what Windows answered. We do not know yet whether it changes anything; see "What to paste", point 7.
- **G-Sync and FreeSync screens:** there is nothing to turn on in the launcher. Its defaults already fit such a screen (60 FPS cap, Mailbox, each finished picture shown at once). The README in the zip says what to turn on in your driver, on the screen and in Windows. Nobody has checked it on such a screen yet; see "What to paste", point 8.
- **Low latency, two corrections:** the launcher passed a "frames ahead" setting to the engine that the engine never read. It is no longer passed, and Low latency works as before. And *Faster screen copy* does work together with *Low latency*; the launcher said it did not.
- **A lost graphics card names what it was given:** when the card stops answering, the first crash report now lists the newest shaders and the oldest unfinished work (`gpu-last:` lines). Before, that needed a second crash in a special run.
- **The report names the right graphics card:** on PCs with two cards, the form listed the first one Windows has. On laptops that was the built-in chip.
- **Draw count in the overlay:** with *Multi-thread rendering* on it was too high, because thrown-away draws were counted twice. It now reads lower. Nothing got slower.
- **Where the main graphics thread's time goes (test versions only):** two lines every 30 seconds, `gt-where:` and `gt-stops:`. They decide whether a bigger change for more FPS is worth building. See "What to paste", point 2.

**Known problems**
- **Radeon RX 400 and RX 500 cards (RX 580 and the like): thin dark lines across the picture in fights.** Several players have this on test 5, and this version does not fix it. We do not know the cause yet and are testing with one of them (report #43). If you have such a card: does v1.3.6 show a clean picture for you? Please tell us. FSR does not work on these cards, so leave *Upscaling / PS5 Pro mode* off; with it on you get PS5 Pro mode without an upscaler, which is much slower.
- **Stretched shapes for a moment:** see the first point of "New since test 5".
- **Cheat "Unlock all gear, emotes and taunts":** on one player's game 01.005 the game closed in menus, after fights and on loading screens while this cheat was on. With it off he had no crash. We don't know the cause yet. **If the game closes, turn this cheat off first.**
- **AMD frame generation:** one player sees strong ghosting. If you see it, tell us where (fighters, crowd or HUD), your card and your screen's refresh rate.
- **Radeon RX 5000 cards:** no confirmed fix yet. Please send a report with the log.
- **Output resolution 720p, 900p and 4K** are untested.

**What to paste**
For each point: click **Open log** on the launcher's Home page after playing, search for the word in `this form`, and paste the lines into a [GitHub report](https://github.com/Womack1127/KytyPS5-UFC6/issues) with your graphics card, CPU and game version. To be sure the lines are from a fight, quit **in the middle of a round** (Esc, *Quit game*).

1. **Stretched shapes or hair spikes.** Play with *Multi-thread rendering* on until you see one. Paste the **last three lines** that start with `old-bytes:` and the last line that starts with `compute chain:`. Then make a file `launcher-env.txt` next to `UFC6-Launcher.exe` with these three lines and play again:
   ```
   KYTY_FORK_TABLE_CHECK=1
   KYTY_FORK_VERTEX_CHECK=1
   KYTY_AHEAD_VERTEX_CHECK=1
   ```
   It can be a little slower. **Do the shapes still appear?** Paste the three `old-bytes:` lines of that run too, then delete the file. If the shapes are new for you since test 5 on an NVIDIA card, also try one run with only `KYTY_CHAIN_FLUSH_ORDER=0` in the file and tell us if they go away.
2. **More FPS (every PC helps, 6-core CPUs most).** Turn *Multi-thread rendering* on, set the *Frame-rate cap* to *Off*, close other programs, and play one whole fight of at least two minutes. Paste the last three lines of each: `gt-where:`, `gt-stops:`, `fork-draws: forks=`, `fork-runs:`, and the one line with `core reserve:`.
3. **Controller lag.** Play a minute of a fight. Paste the **last three pairs** of `latency:` and `latency-order:` lines. In a fight, `draws` in the first line is in the thousands; if it is far lower, the line is from a menu. Tell us what these are set to: *Frame-rate cap*, *Low latency*, *Faster controller reading*, *Faster screen copy*, *Frame generation*, *VSync / Present mode*. To compare two settings, do this once with each and change nothing else.
   - The number estimates the time from the game's reading of the controller until the picture is handed to Windows. It can be about one frame too low or too high, so use it to compare two settings on your own PC, not as the game's true lag. The second line helps us find out how good it is, so please always send both.
   - Not in the number: your controller's and your screen's own delay, pictures waiting in Windows' queue (*Fifo*), and what *Faster screen copy* gains. Please do not turn that option off because of the number.
   - Do not compare a line that has `fg` in it (frame generation) with one without.
   - `KYTY_LATENCY_OVERLAY=1` in `launcher-env.txt` also shows the estimate in the overlay. `KYTY_LATENCY=0` turns all of it off.
4. **Graphics cards with 6 or 8 GB.** Play two or three fights. Paste the **last three lines** that start with `card-memory:`, with your settings for resolution, upscaling and frame generation. They say, in MiB, what we keep of the game's pictures and buffers (we only throw things out when room gets short, so this is more than the game needs) and what our engine adds. `tight` means the card is short of room. If the game closed because memory was full, click **Report a problem** right after it; the form then has such a line in it already.
5. **Stutter.** Click **Report a problem** right after a fight that stuttered. The form says how many long frames there were and shows the three longest ones in play, with what they waited for. Loading screens are counted, but not shown.
6. **Upscaler without PS5 Pro mode.** Play the same fight twice with the same settings, once with the option on and once off, *Frame generation* off. From both logs paste the line that starts with `Upscaler without PS5 Pro mode:` and the lines that start with `PSSR2:`, `DLSS` and `FSR`, with the FPS and *Render > output* from the overlay (F2). If it crashes, send **Report a problem** first, then try once more with *Optimized shaders* off.
7. **Windows power saving.** Paste the one line that starts with `windows-sched:`. If you want to help more: play the same fight once as it is and once with `KYTY_WIN_POWER=0` in `launcher-env.txt`, best on a laptop on battery or with another window in front, and send the `latency:` lines of both.
8. **G-Sync or FreeSync screen on an NVIDIA card.** With the screen's own refresh-rate display on: does the rate follow the game's FPS with *Mailbox*? And with *Fifo*? Which one looks smoother?

**The report that helps most after a crash**
1. Click **Report a problem** right after the crash. The form names what failed, and for a lost graphics card what the card was given.
2. If you can spare another crash: press PLAY. The launcher asks *"Start this one as a crash report run?"* Choose **Yes**. That run is slower and has Multi-thread rendering off; your settings stay as they are. Make the crash happen again and report once more.

**New since v1.3.6 (already in test 5)**
- **The game closed while starting with Low latency on:** *Low latency* started NVIDIA Reflex, and we found a fault in how the engine set Reflex up. Low latency now leaves Reflex out: it keeps the limit of 2 frames ahead, plus AMD Anti-Lag on AMD cards. To test Reflex with the corrected setup, put `KYTY_REFLEX=1` into `launcher-env.txt`. Nobody has tried that on an NVIDIA card yet.
- **Radeon RX 580, one diagonal line:** the full picture is back in menus. Fights show thin lines, see Known problems.
- **Multi-thread rendering:** crashes right after fights and on loading screens (test 1 to 3) are closed; freezes where two drawing threads waited for each other are closed; draws no longer run twice when a thread stops early; three locks per draw are gone from the main graphics thread. If something looks wrong that was fine in test 4, put `KYTY_LOCKED_HOT_PATH=1` into `launcher-env.txt` and tell us.
- **Typing a name in career mode:** the game now waits while the text keyboard is open. Not tried with the game yet, so **please tell us if it works.** If the game hangs at the keyboard, put `KYTY_KEYBOARD_PAUSES_GAME=0` into `launcher-env.txt`.
- **Controls page:** the launcher's sidebar has a *Controls* page for keyboard, mouse and controller buttons. Not tried with a real controller yet.
- **Crowd: Reduced** keeps everybody and only leaves out the crowd's motion step. The old half crowd is in the game's Esc menu as *Half (test)*.
- **After a crash, the launcher says which setting to turn off:** one setting at a time, the gear cheat first when it is on.
- **Reports:** the GitHub form fills in the line that says what failed, and the cheats that are on.
- **NVIDIA's DLSS and frame generation files install themselves:** *GET DLSS* on the Home page, or *Yes* when PLAY asks.
- **DLSS, FSR and frame generation can no longer take the game down when they start:** the game goes on without them, and a note on the screen says so.
- **Frame generation:** the made-up frames used the motion of the wrong frame, and dragged menus, HUD and text along. Both are fixed for AMD FSR and NVIDIA. If menus look wrong, put `KYTY_FRAMEGEN_KEEP_UI=0` into `launcher-env.txt` and tell us whether that helps.
- **AMD FSR frame generation:** it crashed at the start on a player's RX 6700 XT. With the fix it runs for them.
- **AMD cards, Mailbox:** where the driver offers AMD's newer mode (mainly RX 7000 and 9000 cards), Mailbox shows the newest finished picture without tearing. Older cards stay on VSync.
- **A menu in the game with Quit game:** press **Esc**, or hold LB + RB and press Start on a controller.
- **The game as one `.zar` file (experimental):** Settings > Advanced > *.zar file...*. Nobody has run UFC 6 itself from a .zar yet.
- **Game versions 01.004 and 01.005:** PS5 Pro mode, the 3D resolution, other output sizes, 16 of 18 cheats and the Moves page look for the game's code in your version. Copies without `param.json` are recognized by their `eboot.bin`.
- **Messages:** "the game closed by itself", a game that Windows could not start, a weak PC, and a folder with UFC 5 or another game all get a plain message now.
- **Sound:** a buzz from a sound that was played again and again, and a sound clock that ran a little off, are fixed.
- **Fixes from the original KytyPS5** (by nmzik and Senaxx). If something looks wrong that was fine in v1.3.6, try `KYTY_PICTURE_FIXES=0` in `launcher-env.txt`.
- **AMD:** some heavy shaders should run faster. **Intel CPUs with fast and slow cores:** the graphics threads stay on the fast ones.
- **Launcher:** new name and look (Womack Launcher), and a start card with the credits.

**Good to know**
- It is a little slower than v1.3.6, because test versions are built without the speed profile and measure more. Please do not compare its FPS with v1.3.6.
- Your launcher settings are shared with your normal folder.
- To go back, start the launcher in your normal folder.
- `launcher-env.txt` is a plain text file next to `UFC6-Launcher.exe`, one `NAME=value` per line. Delete it after a test.

**Please tell us, also when everything works**
- Did the game freeze or crash? Where: menu, loading, during a fight, or right after it?
- **If it freezes, wait 20 seconds before you close it.** The log then notes where it is stuck.
- Which cheats were on?
- Are game speed, sound and controls normal?
- Your graphics card and your game version.
- On 01.004 or 01.005: please send a report even if all is fine. Its log shows what was found in your version.

**How to report**
1. Click **Report a problem** in the launcher right after it happens. It opens a report on GitHub (you need a free account) and makes a zip.
2. The form fills in the end of the log by itself. Please also paste the lines from "What to paste" as text. Right now we can only read text and pictures, not attached zip or log files; you can still attach the zip for later.
3. Pictures and photos help: drag them into the report and wait until the upload has finished before you post.

Please report on [GitHub](https://github.com/Womack1127/KytyPS5-UFC6/issues), not only on Discord, so that nothing gets lost. To talk about it: [Dynasty Team Discord](https://discord.gg/dynasty-team-1471891718155669779).
