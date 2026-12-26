**This is an untested test version.** It passes our automatic checks, but nobody has played the game on this exact version yet. It may crash or run worse than v1.3.6. If you just want to play, stay on v1.3.6.

Download the zip for your card: **UFC6-Kyty-v1.3.7-test4.zip** (NVIDIA) or **UFC6-Kyty-v1.3.7-test4-AMD.zip** (AMD).

**How to try it**
1. Extract it into a new folder. Do not copy it over your normal one.
2. Copy the `_SaveData` folder from your normal folder into the new one, so your real saves stay safe.
3. Start `UFC6-Launcher.exe` and play a few fights. The first start builds the shaders again and can stutter.

**From test 2 or test 3:** the launcher offers this one when you start it. **From test 1:** please download it yourself.

**New since test 3**
- **Crashes right after fights and on loading screens (test 1 to 3):** two players with an RTX 4090 reported them; v1.3.6 did not have them. We think the cause is in *Multi-thread rendering*: its second drawing thread could read a draw command that the game had already replaced. That is closed now. We found it by reading the code and could not make it happen ourselves, so **please tell us whether the crashes are gone**, above all if you had them.
- **After a crash, the launcher says which setting to turn off:** the Home page and the crash message name one setting to try (first Multi-thread rendering, then frame generation, then the upscaler, and so on). If it crashes again without that one, it names the next. Change one thing at a time. When the log shows the cause, it says that instead.
- **NVIDIA's DLSS and frame generation files install themselves:** *GET DLSS* on the Home page, or *Yes* when PLAY asks, downloads them from NVIDIA (about 59 MB for DLSS, about 276 MB for frame generation) and puts them in place. No more copying files by hand. Checked on GitHub's Windows machine, not yet on a player's PC.
- **The game as one `.zar` file (experimental):** Settings > Advanced > *.zar file...* takes a packed game instead of a folder, which saves disk space. The engine starts from it in our tests, but **nobody has run UFC 6 itself from a .zar yet.** Please tell us if you try it.
- **"The game closed by itself":** some copies of the game quit after a black screen, without an error. The launcher now says so, and says when the folder has no `sce_sys\param.json`, which usually means the copy is not complete.
- **A game that Windows could not start:** when Windows cannot load one of the game's files (an antivirus can remove `version.dll` or `winmm.dll`), the launcher says so instead of only showing a code. The launcher itself no longer loads any DLL from its own folder.
- **Start card:** the game shows a card with the credits for 5 seconds when it starts, and the Esc menu has a *Credits* row.
- **FSR up to 1080p:** the *Upscaler quality* setting now says to use Quality or DLAA there. Lower levels draw the game very small inside.

**Known problems**
- **Crowd: Reduced** flickers on one RX 6800 XT and costs FPS there. If you see that, switch the crowd to On or Off and tell us your card.
- **Typing a name in career mode:** on two players' PCs the graphics card stops answering when the *First name* field opens. No fix yet.
- **DLSS start (NVIDIA):** on one RTX 5060, NVIDIA's own DLSS file crashes when it loads. The game should go on without DLSS. If you see "DLSS could not start", please send the log.
- **Radeon RX 500 cards:** on one RX 580 the game runs, but only a thin diagonal line of the picture shows. If you have such a card, you can help: make a file called `launcher-env.txt` next to the launcher with the line `KYTY_DEBUG_CS_PICTURES=1959d76251878d1d`, start the game, wait a minute once the picture shows, close the game, and attach the PNG files from the `_Pictures` folder to a report.
- **Radeon RX 5000 cards:** no confirmed fix yet. Please send a report with the log.

**New since v1.3.6 (already in test 3)**
- **AMD FSR frame generation:** it crashed at the start on a player's RX 6700 XT. With the fix it runs for them.
- **DLSS, FSR and frame generation can no longer take the game down when they start:** the game goes on without them, and a note on the screen says so.
- **Frame generation:** the made-up frames used the motion of the wrong frame, and dragged menus, HUD and text along. Both are fixed for AMD FSR and NVIDIA. If menus look wrong, put `KYTY_FRAMEGEN_KEEP_UI=0` into `launcher-env.txt` and tell us whether that helps.
- **Freezes with Multi-thread rendering:** the two drawing threads could wait for each other forever. Now neither waits without a way out.
- **AMD cards, Mailbox:** where the driver offers AMD's newer mode (mainly RX 7000 and 9000 cards), Mailbox now shows the newest finished picture without tearing. Older cards stay on VSync. **Please tell us if the picture stutters or stays black.** The fallback is *Fifo* under Settings > Display.
- **Crowd: Reduced** (Settings > Graphics, or Esc in a fight): between On and Off, it draws up to half of the people.
- **A menu in the game with Quit game:** press **Esc**, or hold LB + RB and press Start on a controller. Quit game, Alt+F4 and the window's X wait for a save that is being written.
- **Message for weak PCs:** if your PC is below what the game needs, PLAY says so once. You can still try it.
- **Sound:** a buzz from a sound that was played again and again, and a sound clock that ran a little off, are fixed.
- **Copies of the game without `param.json`** are recognized by their `eboot.bin`, and the launcher says so when you pick UFC 5 or another game.
- **Game versions 01.004 and 01.005:** PS5 Pro mode, the 3D resolution, other output sizes, 16 of 18 cheats and the Moves page now look for the game's code in your version.
- **Fixes from the original KytyPS5** (by nmzik and Senaxx): for calls that could end the game, for pictures that could show old contents, and for game threads that could miss a signal. If something looks wrong that was fine before, try `KYTY_PICTURE_FIXES=0` in `launcher-env.txt`.
- **AMD:** some heavy shaders should run faster, and *Low latency* now also uses AMD Anti-Lag when your driver has it. **Intel CPUs with fast and slow cores:** the graphics threads stay on the fast ones.
- **Launcher:** new name and look (Womack Launcher). Crash messages say where to send the report.

**Good to know**
- It is a little slower than v1.3.6, because test versions are built without the speed profile. Please do not compare its FPS with v1.3.6.
- Your launcher settings are shared with your normal folder.
- To go back, start the launcher in your normal folder.

**Please tell us, also when everything works**
- Did the game freeze or crash? Where: menu, loading, during a fight, or right after it?
- **If it freezes, wait 20 seconds before you close it.** The log then notes where it is stuck.
- Was *Multi-thread rendering* on? If you turned it off because of crashes on test 3, please try it on again.
- Are game speed, sound and controls normal?
- Your graphics card and your game version.
- On 01.004 or 01.005: please send a report even if all is fine. Its log shows what was found in your version.

**How to report**
1. Click **Report a problem** in the launcher right after it happens. It opens a report on GitHub (you need a free account) and makes a zip.
2. Drag the zip into the report.
3. **Please also paste the log as text:** open the zip, open the file that ends in `_play.log`, copy the last 40 lines and paste them into the report. We can often help faster that way. Your Windows, PC and player names are already taken out of that file.

Please report on [GitHub](https://github.com/Womack1127/KytyPS5-UFC6/issues), not only on Discord, so that nothing gets lost. To talk about it: [Dynasty Team Discord](https://discord.gg/dynasty-team-1471891718155669779).
