**This is an untested test version.** It passes our automatic checks, but nobody has played the game on this exact version yet. It may crash or run worse than v1.3.6. If you just want to play, stay on v1.3.6.

Download the zip for your card: **UFC6-Kyty-v1.3.7-test10.zip** (NVIDIA) or **UFC6-Kyty-v1.3.7-test10-AMD.zip** (AMD).

**How to try it**
1. Extract it into a new folder. Do not copy it over your normal one.
2. Copy the `_SaveData` folder from your normal folder into the new one, so your real saves stay safe.
3. Start `UFC6-Launcher.exe` and play a few fights. The first start builds the shaders again and can stutter.

**From test 2 to test 9:** the launcher offers this one when you start it. **From test 1:** please download it yourself.

**What this version is for**
Test 10 is test 9 with a small change: the card at the start and the rules for passing the program on. It plays the same as test 9 and is not faster. Your reports from test 7, 8 and 9 are what the next speed work is built on, so please keep playing.

You do not have to paste or measure anything. If you already said *Yes* to reports in test 9, the launcher does not ask again.

**New since test 9**
- **The card at the start of the game** names Womack1127 and the Dynasty Team, the copyright and the license (GPL-2.0), and stays for nine seconds instead of five.
- **NOTICE.md says plainly what anyone who passes this program on has to do,** also with changes: keep the copyright notices, say what was changed, give the source code, and keep an announcement with the copyright and the license on the screen at the start.

**New since test 8 (already in test 9)**
- **This test version starts the game only when it may send reports:** test versions are there to find faults before a release, and that only works when your reports reach us. So the launcher asks everybody once more, also if you answered in an earlier test version, and shows again what is in a report and what is taken out first. With *Yes*, everything works as before. Without it, the settings, the controls, the cheats pages, updates and **Report a problem** still work, but PLAY shows the question instead of starting the game. If you would rather not send reports, that is fine: please use the [release version](https://github.com/Womack1127/KytyPS5-UFC6/releases/latest). It never sends reports by itself and asks nothing about them. A report that cannot get through (no internet, a firewall) never keeps you from playing. What is sent, at most five a day, has not changed.
- **A new name:** the launcher is called *Haymaker by Womack* now. The program's file name, your settings and your saves stay as they are.
- **Reports say more:** one line for the whole game (FPS in fights: median, lowest, highest; the slowest 1% of frames in ms), frame times every 30 seconds, how busy the processor's threads were, and what one fight frame is made of (shadow maps, passes, crowd). If the game gives up on its draw workers or stops for 12 seconds, the report also carries the lines that say where the engine's drawing threads stood, with names of program files and functions (a file name with anything but plain letters is taken out). The question shows all of this.
- **A no is kept more strictly:** in test 7 and 8, a report that Google's form found too large was sent again smaller, up to four times, without looking at your answer again. If you switched reports off in those seconds, the smaller ones still went. Now the answer is read again before every send.
- **The speed-up that the launcher tries by itself, more careful:** (1) the part underneath it (descriptor buffers) is no longer tried on its own: it gave no FPS where it ran and ended the game on three PCs. (2) The comparison games found "differences" on two PCs. As far as we can tell they were a fault of the comparison and not of the speed-up; the comparison is repaired and those PCs are compared again. (3) Two normal games come before each comparison game, and at most ten comparison games are tried. (4) If a comparison or speed-up game ends badly on your PC, the speed-up stays off there, also in later versions, until we have repaired the cause. (5) A game that lost its draw workers counts neither for nor against the speed-up. (6) The engine counts whether every remembered draw was really drawn, and the launcher switches the speed-up off when that does not add up (that was the fault of test 7).
- **"The game's window stopped answering":** when Windows or you close a game whose window no longer answers, the launcher says so instead of calling it an unknown crash. The first start after an update is slow, because the shaders are built again: give it time.
- **A `mods` folder (for modders, off unless the folder is there):** files in a folder named `mods` beside the engine are used in place of the game's files of the same name; the game folder itself is only read, never written. Program code in `mods` is left out. Paths that climb out of their folder are refused. To switch it off: `KYTY_MODS=0` in launcher-env.txt.
- **Two players:** only player 1's gamepad opens our menu, a gamepad that is pulled out is reported to the game, the one that comes back gets its player again, and Settings has a row *Player 1 plays with: Controller / Keyboard*.
- **Not in this version:** changes to the draw workers themselves. We first want to see where they get stuck.

**New since test 7 (already in test 8)**
- **The drawing shortcut left out shadows (a fault of test 7, repaired):** in games in which the launcher had switched the shortcut fully on, repeated draws that only write depth were left out. That is mostly shadows, so such a game could look wrong, and it may have shown more FPS than is real, because it did less work. Now such draws are always drawn the normal way. The launcher starts its tries from the beginning in this version, so a shortcut that you switched off in test 7 is tried again. Please keep clicking *Yes, switch it off* when a game with it looks wrong.

**New since test 6 (already in test 7)**
- **Reports that send themselves, if you say yes:** at its first start the launcher asks once whether it may send us a report after a game, and shows what is in it. With *Yes* it sends, at most five times a day: the parts of your PC, your launcher settings and cheats, the game version, how the game ended, the start and the end of the log, the speed measurements, and, if the game or a part of it got stuck, the lines of the log that say where. Before that it takes out your Windows user name, your PC's name, your player name and all folder paths, and in the log it keeps only words that the engine itself prints (and, in the lines that say where something got stuck, names of program files and functions). The reports go to a Google form of this project. With *No* nothing is sent. Settings > Advanced has the switch, and a button that opens the last report that was sent, so you can read exactly what went out. **No Windows PC has sent a real report with this yet.** If that row says "could not be sent", please tell us. We cannot answer these reports, because they do not say who you are; for a problem you want an answer to, click **Report a problem** as before.
- **A speed-up that the launcher tries by itself (only with reports on):** in some games the engine remembers finished draws and uses them again when the game draws the same thing the same way. That may give FPS, or nothing: nobody has measured it yet. The launcher changes between games. Some run as always. Some only compare the shortcut with the normal drawing; those run slower on purpose. Only after a clean comparison with fights in it does a game really draw with it, and every report says which kind of game it was. You may notice a few FPS more or less from one game to the next, and more stutter in the first minutes of a game. **If the picture was wrong** (shadows, blood, the crowd, the HUD, parts cut off), close the game and click *Yes, switch it off* when the Home page asks "Was the picture wrong?". After that click, or when the launcher takes the speed-up for the cause of a crash or freeze, it stays off on your PC at least until the next version. To switch all of it off: Settings > Advanced > *Try speed-ups by itself*.
- **Multi-thread rendering, one repair:** at the end of a draw worker's part, the main graphics thread was not told what that part had written, so a later draw could read old data for a frame. We do not know whether this is the cause of the stretched shapes, but it is one real way they could happen. It is repaired for everybody. If something looks wrong that was fine in test 6, put `KYTY_FORK_TAIL_FIX=0` into `launcher-env.txt` and tell us whether that helps.
- **Your name in career mode shows how much room is left:** the name box counts the 16 places the game has. A to Z, digits and spaces take 1, most other letters 2, Korean, Japanese and Chinese letters 3, emoji 4.
- **Five more languages:** Portuguese (Brazil), Spanish, Russian, Korean and Turkish. The launcher starts in your Windows language if it is one of them; *Launcher language* is the first row under Settings > Display. The translations were made and cross-checked by AI. No native speaker has read them yet, so tell us the page and the text when something reads wrong or does not fit. Reports and logs stay English.
- **Report a problem carries the measurements:** the GitHub form has a new field, *Measurements*, that the launcher fills in with the measuring lines of your last game. It reaches us with one click.
- **More measuring (test versions only):** next to `gt-where:` there are three new lines every 30 seconds, `gt-cache:`, `gt-buffers:` and `gt-draw:`, and one line at the start, `memroutes:`, that says what your graphics driver offers. With *Multi-thread rendering* on there are two more, `gt-fork:` and `gt-fork2:`: how many draws the draw workers got, how many of them had to be done again and why, and what other ways of sharing them out could bring. They change no picture and cost about half a percent of the speed, by our estimate. See "If you want to help more", point 2.
- **Graphics cards with 6 or 8 GB get memory back (test versions only):** when your card is short of room, the engine now frees what it only keeps for later, and tries once more when the card refuses a picture. The `card-memory:` lines say how much (`freed`). Nobody has run this on a real card. If textures look broken, or it stutters more than test 6, put `KYTY_CARD_GIVE_BACK=0` into `launcher-env.txt` and tell us. See "If you want to help more", point 4.

**Known problems**
- **A black screen with "Waiting for frames" and nothing else:** on one player's PC the game's `eboot.bin` had been changed by another program before our launcher saw it. If you get this, put the original `eboot.bin` from your own copy of the game back, and try *Upscaling / PS5 Pro mode* off.
- **Radeon RX 400 and RX 500 cards (RX 580 and the like) are not supported.** The picture only works at *Render* 720p, with thin dark lines across it in fights; at *Render* 1080p it is broken. We could not find the cause and have stopped working on these cards. FSR does not work on them either, so leave *Upscaling / PS5 Pro mode* off.
- **Stretched shapes or hair spikes for a moment:** not fixed yet. See "If you want to help more", point 1.
- **Cheat "Unlock all gear, emotes and taunts":** on one player's game 01.005 the game closed in menus, after fights and on loading screens while this cheat was on. With it off he had no crash. We don't know the cause yet. **If the game closes, turn this cheat off first.**
- **AMD frame generation:** one player sees strong ghosting. If you see it, tell us where (fighters, crowd or HUD), your card and your screen's refresh rate.
- **Radeon RX 5000 cards:** no confirmed fix yet. Please send a report with the log.
- **Output resolution 720p, 900p and 4K** are untested.

**If you want to help more (nobody has to)**
With *Yes* to the reports, everything we need reaches us by itself, and you can stop reading here. The points below are for those who like to dig: each compares two runs, which the launcher cannot do for you. Click **Open log** on the launcher's Home page after playing, search for the word in `this form`, and paste the lines into a [GitHub report](https://github.com/Womack1127/KytyPS5-UFC6/issues) with your graphics card, your CPU and your settings.

1. **Stretched shapes or hair spikes.** Play with *Multi-thread rendering* on until you see one. Paste the **last three lines** that start with `old-bytes:` and the last line that starts with `compute chain:`. Then make a file `launcher-env.txt` next to `UFC6-Launcher.exe` with these three lines and play again:
   ```
   KYTY_FORK_TABLE_CHECK=1
   KYTY_FORK_VERTEX_CHECK=1
   KYTY_AHEAD_VERTEX_CHECK=1
   ```
   It can be a little slower. **Do the shapes still appear?** Paste the three `old-bytes:` lines of that run too, then delete the file. If the shapes are new for you since test 5 on an NVIDIA card, also try one run with only `KYTY_CHAIN_FLUSH_ORDER=0` in the file and tell us if they go away.
2. **More FPS (every PC helps; an older PC with six cores and a very fast one help most).** Set the *Frame-rate cap* to *Off*, close other programs, and play at least three fights, 10 to 15 minutes in all, with about a minute in a menu between two fights. If your PC is fast, also choose the lowest resolution, so that the graphics card is not the limit. Then let the report go by itself (it has all lines), or click **Report a problem** and add the zip file: the *Measurements* field has only the most important lines, and never `gt-fork:` and `gt-fork2:`. If you can, play a second session with *Multi-thread rendering* off and send that one, too. To paste by hand: all lines that start with `gt-where:`, `gt-cache:`, `gt-buffers:`, `gt-draw:`, `gt-stops:`, `gt-fork:` and `gt-fork2:`, in the order they have in the log, and the lines `memroutes:`, `portability:`, `core reserve:`, one `fork-runs:` and one `fork-draws:`.
3. **Controller lag.** Play a minute of a fight. Paste the **last three pairs** of `latency:` and `latency-order:` lines. In a fight, `draws` in the first line is in the thousands; if it is far lower, the line is from a menu. Tell us what these are set to: *Frame-rate cap*, *Low latency*, *Faster controller reading*, *Faster screen copy*, *Frame generation*, *VSync / Present mode*. To compare two settings, do this once with each and change nothing else.
   - The number estimates the time from the game's reading of the controller until the picture is handed to Windows. It can be about one frame too low or too high, so use it to compare two settings on your own PC, not as the game's true lag. The second line helps us find out how good it is, so please always send both.
   - Not in the number: your controller's and your screen's own delay, pictures waiting in Windows' queue (*Fifo*), and what *Faster screen copy* gains. Please do not turn that option off because of the number.
   - Do not compare a line that has `fg` in it (frame generation) with one without.
   - `KYTY_LATENCY_OVERLAY=1` in `launcher-env.txt` also shows the estimate in the overlay. `KYTY_LATENCY=0` turns all of it off.
4. **Graphics cards with 6 or 8 GB.** Play two or three fights. Paste the **last three lines** that start with `card-memory:`, with your settings for resolution, upscaling and frame generation. They say, in MiB, what we keep of the game's pictures and buffers (we only throw things out when room gets short, so this is more than the game needs) and what our engine adds. `tight` means the card is short of room, `freed` says how much unused memory of ours we gave back to your card, and a line with `rescued` says that a picture only found room after that. If the game closed because memory was full, click **Report a problem** right after it; the form then has such a line in it already.
5. **Stutter.** Click **Report a problem** right after a fight that stuttered. The form says how many long frames there were and shows the three longest ones in play, with what they waited for. Loading screens are counted, but not shown.
6. **Upscaler without PS5 Pro mode.** Play the same fight twice with the same settings, once with the option on and once off, *Frame generation* off. From both logs paste the line that starts with `Upscaler without PS5 Pro mode:` and the lines that start with `PSSR2:`, `DLSS` and `FSR`, with the FPS and *Render > output* from the overlay (F2). If it crashes, send **Report a problem** first, then try once more with *Optimized shaders* off.
7. **Windows power saving.** Paste the one line that starts with `windows-sched:`. If you want to help more: play the same fight once as it is and once with `KYTY_WIN_POWER=0` in `launcher-env.txt`, best on a laptop on battery or with another window in front, and send the `latency:` lines of both.
8. **G-Sync or FreeSync screen on an NVIDIA card.** With the screen's own refresh-rate display on: does the rate follow the game's FPS with *Mailbox*? And with *Fifo*? Which one looks smoother?

**The report that helps most after a crash**
1. Click **Report a problem** right after the crash. The form names what failed, and for a lost graphics card what the card was given.
2. If you can spare another crash: press PLAY. The launcher asks *"Start this one as a crash report run?"* Choose **Yes**. That run is slower and has Multi-thread rendering off; your settings stay as they are. Make the crash happen again and report once more.

**New since v1.3.6 (already in test 6)**
- **Stretched shapes and hair spikes (not fixed yet, but now measured):** some players see huge triangles for a frame, or hair pulled into a long spike. We found two things that could cause it. One is closed on NVIDIA cards (the order of two steps of the frame). For the other, every log now counts how often it happens on your PC, and three switches try the fix. See "If you want to help more", point 1. **If you see these shapes, that paste is the most useful thing you can send.**
- **A full graphics card says so:** when the card's memory is full, the game now ends with that reason, and the launcher tells you what to turn down. Before, it closed with "failed to create image" and nothing else.
- **Graphics memory in the log:** every 30 seconds a `card-memory:` line says what is on your card and how much of it our engine adds. For 6 and 8 GB cards, see "If you want to help more", point 4.
- **Upscaler without PS5 Pro mode (new option, off, experimental):** the last row under Settings > Graphics. DLSS or FSR still makes the big picture, but the game leaves out the PS5 Pro extras such as ray-traced shadows. It can only help if your graphics card is the limit. **Nobody has measured a gain, and its only test so far, on 6 December, ended in a crash.** Choose DLSS or FSR in *Upscaling / PS5 Pro mode* first. It also looks for the game's code on 01.004 and 01.005; if it does not find it, PS5 Pro mode stays on, and Home says so after the game (*Last start: ...*). On those versions there is a small chance that it picks the wrong code and the game closes; turning the option off cures that. See "If you want to help more", point 6.
- **Stutter in the report:** a frame that takes 50 ms or more now gets a short `hitch:` line that says what it waited for. **Report a problem** carries the three longest frames of your fights in a field of its own. If the game stutters in a fight, click it right after.
- **Controller lag as a number (for testers):** two lines every 5 seconds, `latency:` and `latency-order:`. See "If you want to help more", point 3.
- **Windows:** test versions ask Windows not to save power on the game and to keep its timers exact. One line at the top of the log, `windows-sched:`, says what Windows answered. We do not know yet whether it changes anything; see "If you want to help more", point 7.
- **G-Sync and FreeSync screens:** there is nothing to turn on in the launcher. Its defaults already fit such a screen (60 FPS cap, Mailbox, each finished picture shown at once). The README in the zip says what to turn on in your driver, on the screen and in Windows. Nobody has checked it on such a screen yet; see "If you want to help more", point 8.
- **Low latency, two corrections:** the launcher passed a "frames ahead" setting to the engine that the engine never read. It is no longer passed, and Low latency works as before. And *Faster screen copy* does work together with *Low latency*; the launcher said it did not.
- **A lost graphics card names what it was given:** when the card stops answering, the first crash report now lists the newest shaders and the oldest unfinished work (`gpu-last:` lines). Before, that needed a second crash in a special run.
- **The report names the right graphics card:** on PCs with two cards, the form listed the first one Windows has. On laptops that was the built-in chip.
- **Draw count in the overlay:** with *Multi-thread rendering* on it was too high, because thrown-away draws were counted twice. It now reads lower. Nothing got slower.
- **Where the main graphics thread's time goes (test versions only):** two lines every 30 seconds, `gt-where:` and `gt-stops:`. They decide whether a bigger change for more FPS is worth building. See "If you want to help more", point 2.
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
2. The form fills in the end of the log and the measurements by itself. Right now we can only read text and pictures, not attached zip or log files; you can still attach the zip for later.
3. Pictures and photos help: drag them into the report and wait until the upload has finished before you post.
4. The reports that the launcher sends by itself help us see what happens on many PCs, but they have no name on them and we cannot ask back. For anything you want fixed, please also report it as above.

Please report on [GitHub](https://github.com/Womack1127/KytyPS5-UFC6/issues), not only on Discord, so that nothing gets lost. To talk about it: [Dynasty Team Discord](https://discord.gg/dynasty-team-1471891718155669779).
