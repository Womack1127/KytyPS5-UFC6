@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Our own build of the new engine, Pro mode and DLSS off, 720p patch file copied from PORTHEON.
rem It uses its own COPY of the save in run\_SaveData: progress made here does not go back to PORTHEON.
cd /d "%~dp0"
rem this fork turns PS5 Pro mode ON unless told otherwise
set KYTY_TRINITY_MODE=0
set KYTY_BDA_ZERO_PAGE=0
rem tell the game it is on a 1080p screen, as PORTHEON does; otherwise it renders for 4K
set KYTY_VIDEO_OUT_FHD=1
rem cap at 60 FPS (a quarter of the 240 Hz screen) for even pacing; delete this line to uncap
set KYTY_DEBUG_FRAME_LIMIT_MS=16.668
set KYTY_DEBUG_SKIP_SHADERS=f09e3f823e353e6f
rem TEST: three engine switches aimed at the early-fight dips (copy-back waits, unmap waits, uploads)
set KYTY_READBACK_QUEUE=1
set KYTY_UNMAP_SKIP_DRAIN=1
set KYTY_STAGING_DEVICE=1
rem this one renders at 1600x900 instead of 720p; the log name ends in _900 so the two launchers' runs can be compared
rem PROFILE: time each GPU pass and shader; for measuring only, not for normal play
set KYTY_GPU_ZONES=1
rem TEST: skip re-copying memory that has not changed (page history), and report upload volumes
set KYTY_PAGE_HISTORY=1
set KYTY_HOT_DEMOTE=4
set KYTY_WINDOW_HISTORY=1
set KYTY_DEBUG_BDA_STATS=1
for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss"') do set STAMP=%%t
echo Starting UFC 6 with our build. Log: _Logs\%STAMP%_uploads.log
kyty_emulator.exe --game "%UFC6_GAME%" --screen-width 2560 --screen-height 1440 --fullscreen --present-mode Mailbox --console-language 18 --user-name Player --redzone --hide-cursor --no-splash --dualsense-fix --perf-overlay true --gpu-timestamp-scale 100 --gpu-frames-ahead 1 --async-pipelines false --trophy-notifications false --game-patch "%~dp0portheon-patch-900.json" --vblank-frequency 120 --drain-stats 30 > "_Logs\%STAMP%_uploads.log" 2>&1
echo Exit code %errorlevel%
pause
