@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Same as Play-test-switches.cmd (720p, 60 FPS cap), but with the build that adds the UFC 5 fork's
rem missing changes (idle buffer cleanup; shadow skipping, off) and turns on two Peepo features
rem the daily launcher leaves off: background pipeline creation and fewer GPU submits.
rem It uses its own COPY of the save in run\_SaveData: progress made here does not go back to PORTHEON.
cd /d "%~dp0"
set KYTY_TRINITY_MODE=0
set KYTY_BDA_ZERO_PAGE=0
set KYTY_VIDEO_OUT_FHD=1
set KYTY_DEBUG_FRAME_LIMIT_MS=16.668
set KYTY_DEBUG_SKIP_SHADERS=f09e3f823e353e6f
set KYTY_READBACK_QUEUE=1
set KYTY_UNMAP_SKIP_DRAIN=1
set KYTY_STAGING_DEVICE=1
rem NEW: a finished guest command list waits to be submitted until 1 ms after the last submit
rem (the game sends ~50 a frame). Delete this line to compare without it.
set KYTY_SUBMIT_MIN_INTERVAL_US=1000
rem NEW (on by default in this build): unused buffers are freed after 60 frames. 0 turns it off.
rem set KYTY_BUFFER_IDLE_FRAMES=0
rem NEW (off by default): draw the shadow map on one frame in N. Untested; changes the picture.
rem set KYTY_SHADOW_INTERVAL=2
for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss"') do set STAMP=%%t
echo Starting UFC 6 with the merge build. Log: _Logs\%STAMP%_merge.log
rem GPU clocks, temperature, power and throttle reasons every 2 s, to tell a heavier scene from a
rem slower (hot or power-capped) GPU. Stopped when the game exits.
start "gpu-log" /min nvidia-smi --query-gpu=timestamp,pstate,clocks.gr,clocks.mem,temperature.gpu,power.draw,enforced.power.limit,utilization.gpu,memory.used,clocks_event_reasons.active --format=csv -lms 2000 -f "_Logs\%STAMP%_gpu.csv"
kyty_emulator-merge.exe --game "%UFC6_GAME%" --screen-width 2560 --screen-height 1440 --fullscreen --present-mode Mailbox --console-language 18 --user-name Player --redzone --hide-cursor --no-splash --dualsense-fix --perf-overlay true --gpu-timestamp-scale 100 --gpu-frames-ahead 1 --async-pipelines true --trophy-notifications false --game-patch "%~dp0portheon-patch.json" --vblank-frequency 120 --drain-stats 30 > "_Logs\%STAMP%_merge.log" 2>&1
echo Exit code %errorlevel%
taskkill /im nvidia-smi.exe /f >nul 2>&1
pause
