**This is an untested test version.** It passes our automatic checks, but nobody has played the game on this exact version yet. It may crash or run worse than v1.3.6. If you just want to play, stay on v1.3.6.

Download the zip for your card: **UFC6-Kyty-v1.3.7-test3.zip** (NVIDIA) or **UFC6-Kyty-v1.3.7-test3-AMD.zip** (AMD).

**How to try it**
1. Extract it into a new folder. Do not copy it over your normal one.
2. Copy the `_SaveData` folder from your normal folder into the new one, so your real saves stay safe.
3. Start `UFC6-Launcher.exe` and play a few fights. The first start builds the shaders again and can stutter.

**From test 2:** the launcher offers this one when you start it. **From test 1:** please download it yourself.

**New since test 2**
- **AMD FSR frame generation on NVIDIA cards:** on an RTX 5060 the graphics card stopped answering at the first pictures, and the game closed. The engine gave AMD's code an extra picture for its own text. It no longer does. The same change already helped a player's RX 6700 XT in test 2.
- **DLSS, FSR and frame generation can no longer take the game down when they start:** if NVIDIA's or AMD's code crashes there, the game goes on without it, a note on the screen says so, and the log names the step.
- **AMD cards, Mailbox:** AMD's drivers have no Mailbox mode, so this setting was plain VSync until now. Where the driver offers AMD's newer mode (mainly RX 7000 and 9000 cards with a current driver), it now shows the newest finished picture without tearing, which should mean less input lag. Older cards stay on VSync. Not tested on a Radeon yet: **please tell us if the picture stutters or stays black.** The fallback is *Fifo* under Settings > Display.
- **Crowd: Reduced** (Settings > Graphics, or Esc in a fight): new, between On and Off. It draws up to half of the people. Nobody has seen it in the game yet. **Please tell us how it looks and whether your FPS go up.** Missing people are expected; missing heads or bodies are not.
- **Message for weak PCs:** if your PC is below what the game needs, PLAY says so once, with what is too small. You can still try it. We set the limits (for example 4 GB of video memory or 8 GB of RAM) by the reports we got. **If you see it and the game runs fine, please tell us.**
- **Sound:** a sound that the game stopped feeding was played again and again, which can buzz, and the sound clock ran a little off. Both are fixed, with two changes from the original KytyPS5.
- **Frame generation, menus and text:** the made-up frames dragged menus, HUD and text along with the picture behind them, on AMD's code for certain. Anything that stands still now stays out of the made-up frames, with AMD FSR and with NVIDIA. In our test, letters were off by 87 to 110 of 255 brightness steps before, and by 0 to 6 now. A menu that slides or fades can still smear until it stands still. **Please tell us how menus look for you.** If something looks wrong, put `KYTY_FRAMEGEN_KEEP_UI=0` into a file called `launcher-env.txt` next to the launcher, and tell us whether that helps.
- **A menu in the game with Quit game:** press **Esc**, click the button that shows when you move the mouse, or hold LB + RB and press Start on a controller.
- **Clean exit:** Quit game, Alt+F4 and the window's X wait for a save that is being written. The log no longer ends with "Unhandled host exception" after a normal exit.
- **Fixes from the original KytyPS5** (by nmzik and Senaxx): two for calls that could end the game or return a wrong answer (sound, voice chat, fonts, clock), five for pictures that could show old or wrong contents. If something looks wrong that was fine in test 2, try `KYTY_PICTURE_FIXES=0` in `launcher-env.txt`.

**Known problems**
- **DLSS start (NVIDIA):** on one RTX 5060, NVIDIA's own DLSS file crashes when it loads. We don't know the cause yet. This version should go on without DLSS instead of closing. If you see "DLSS could not start", please send the log: it names the file that failed.
- Radeon RX 500 cards: on one RX 580 the game runs, but only a thin diagonal line of the picture shows. We are looking for the cause.
- Radeon RX 5000 cards: one RX 5500 XT still crashed on test 1. If you have such a card, please send a report with the log.

**New since v1.3.6 (already in test 2)**
- **AMD FSR frame generation:** it crashed at the start on a player's RX 6700 XT. With this fix, the game runs for them with frame generation on.
- **Frame generation, shaking picture:** the made-up frames used the motion of the wrong frame, or were missing. In our test, 5 of 7 were in the wrong place and one was missing; now all are where they belong.
- **Copies of the game without `param.json`** are recognized by their `eboot.bin`, and the launcher says so when you pick UFC 5 or another game.
- **Freezes with Multi-thread rendering:** the two drawing threads could wait for each other forever. The game then stood still, or closed after about 20 seconds. Now neither waits for the other without a way out. If the second thread still gets stuck, the game should go on without it after about 3 seconds.
- **Game threads:** signals between the game's threads could get lost, which can freeze a game. In our test the old code missed 295 of 300, the new code none.
- **Math like the PS5:** the game now runs its math in the console's faster mode.
- **A crash after fights:** a finished thread's memory was used again too early. It may be behind some crashes at the end of a fight.
- **AMD:** one reason why Radeon RX 5000 cards could not start the game is gone (see the known problems). Some heavy shaders should run faster. *Low latency* (Settings > Graphics) now also uses AMD Anti-Lag when your driver has it.
- **Intel CPUs with fast and slow cores:** the graphics threads now stay on the fast ones.
- **Game versions 01.004 and 01.005:** PS5 Pro mode with DLSS or FSR, the 3D resolution, other output sizes, 16 of 18 cheats and the Moves page now look for the game's code in your version. Before, most of these did nothing there, or only half of it.
- **Launcher:** new name and look (Womack Launcher). After a crash it says why, when the log shows something you can fix.
- **Crash messages** now say where to send the report.

**Good to know**
- It is a little slower than v1.3.6, because test versions are built without the speed profile. Please do not compare its FPS with v1.3.6.
- Your launcher settings are shared with your normal folder.
- To go back, start the launcher in your normal folder.

**Please tell us, also when everything works**
- Did the game freeze or crash? Where: menu, loading, during a fight, or right after it?
- **If it freezes, wait 20 seconds before you close it.** The log then notes where it is stuck.
- Was *Multi-thread rendering* on? If you turned it off because of freezes, please try it again.
- Are game speed, sound and controls normal?
- Your graphics card and your game version.
- On 01.004 or 01.005: please send a report even if all is fine. Its log shows what was found in your version.

**How to report**
1. Click **Report a problem** in the launcher right after it happens. It opens a report on GitHub (you need a free account) and makes a zip.
2. Drag the zip into the report.
3. **Please also paste the log as text:** open the zip, open the file that ends in `_play.log`, copy the last 40 lines and paste them into the report. We can often help faster that way. Your Windows, PC and player names are already taken out of that file.

Please report on [GitHub](https://github.com/Womack1127/KytyPS5-UFC6/issues), not only on Discord, so that nothing gets lost. To talk about it: [Dynasty Team Discord](https://discord.gg/dynasty-team-1471891718155669779).
