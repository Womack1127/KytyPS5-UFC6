**This is an untested test version.** It passes our automatic checks, but nobody has played the game on it yet, on any graphics card. It may crash or run worse than v1.3.6. If you just want to play, stay on v1.3.6.

Download the zip for your card: **UFC6-Kyty-v1.3.7-test1.zip** (NVIDIA) or **UFC6-Kyty-v1.3.7-test1-AMD.zip** (AMD).

**How to try it**
1. Extract it into a new folder. Do not copy it over your normal one.
2. Copy the `_SaveData` folder from your normal folder into the new one, so your real saves stay safe.
3. Start `UFC6-Launcher.exe` and play a few fights. The first start builds the shaders again and can stutter.

Newer test versions: the launcher offers them when you start it. Coming from test 1, you have to download this one yourself.

**New**
- **Freezes with Multi-thread rendering:** the two drawing threads could wait for each other forever. The game then stood still, or closed after about 20 seconds. Now neither waits for the other without a way out. If the second thread still gets stuck, the game should go on without it after about 3 seconds.
- **Game threads:** signals between the game's threads could get lost, which can freeze a game. In our test the old code missed 295 of 300, the new code none.
- **Math like the PS5:** the game now runs its math in the console's faster mode.
- **A crash after fights:** a finished thread's memory was used again too early. It may be behind some crashes at the end of a fight.
- **AMD:** Radeon RX 5000 cards should be able to start the game now. Some heavy shaders should run faster. *Low latency* (Settings > Graphics) now also uses AMD Anti-Lag when your driver has it.
- **AMD FSR frame generation:** the finished picture went to AMD's code in the wrong state, and on AMD cards the F2 panel is no longer drawn by AMD's code, which is where a player's RX 6700 XT crashed at the start. If it crashed for you, please try it again.
- **Intel CPUs with fast and slow cores:** the graphics threads now stay on the fast ones.
- **Game versions 01.004 and 01.005:** PS5 Pro mode with DLSS or FSR, the 3D resolution, other output sizes, 16 of 18 cheats and the Moves page now look for the game's code in your version. Before, most of these did nothing there, or only half of it.
- **Launcher:** new name and look (Womack Launcher). After a crash it says why, when the log shows something you can fix.
- **Incomplete game folders:** Home warns when `sce_sys\param.json` is missing from your game folder, and the engine then still uses its UFC 6 settings. If you see the warning, please copy the whole `sce_sys` folder from your game dump next to `eboot.bin`.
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
