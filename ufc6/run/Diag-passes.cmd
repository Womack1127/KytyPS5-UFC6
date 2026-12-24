@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Frame-pass capture of the main menu: Diag-passes.cmd 1080|900 [full|win] [speed]
rem Starts the test engine windowed, waits 75 s on the menu, records 2 frames of passes, closes the game.
setlocal
cd /d "%~dp0"
if "%1"=="900" (set DISP=9395A007) else (set DISP=8BB59807)
powershell -NoProfile -Command "(Get-Content -Raw 'portheon-patch.json').Replace('488D15AFBF9807','488D15%DISP%') | Set-Content -NoNewline -Encoding ascii '_diag-patch.json'"
set KYTY_TRINITY_MODE=0
set KYTY_BDA_ZERO_PAGE=0
set KYTY_VIDEO_OUT_FHD=1
set KYTY_DEBUG_SKIP_SHADERS=f09e3f823e353e6f
set KYTY_DEBUG_FRAME_LIMIT_MS=16.668
set KYTY_DEBUG_FRAME_PASSES=%~dp0_passes.trigger
set KYTY_DEBUG_FRAME_PASSES_COUNT=2
set KYTY_DEBUG_IMAGE_USERS=11c1450000
set EXTRA=
if "%4"=="nocap" set KYTY_DEBUG_FRAME_LIMIT_MS=
if "%4"=="diag" set EXTRA=--drain-stats 30
if "%4"=="exact" (set KYTY_DEBUG_FRAME_LIMIT_MS=& set EXTRA=--hide-cursor --gpu-timestamp-scale 100 --drain-stats 30)
set SCREEN=--screen-width 1920 --screen-height 1080
if "%2"=="full" set SCREEN=--screen-width 2560 --screen-height 1440 --fullscreen
if "%3"=="speed" (set KYTY_READBACK_QUEUE=1& set KYTY_UNMAP_SKIP_DRAIN=1& set KYTY_STAGING_DEVICE=1& set KYTY_SUBMIT_MIN_INTERVAL_US=1000& set KYTY_GPU_ZONES=1)
for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss"') do set STAMP=%%t
del _passes.trigger 2>nul
start "" /b kyty_emulator-merge.exe --game "%UFC6_GAME%" %SCREEN% --present-mode Mailbox --console-language 18 --user-name Player --redzone --no-splash --dualsense-fix --perf-overlay true --gpu-frames-ahead 1 --async-pipelines true --trophy-notifications false --game-patch "%~dp0_diag-patch.json" --vblank-frequency 120 %EXTRA% > "_Logs\%STAMP%_passes%1%2%3%4.log" 2>&1
powershell -NoProfile -Command "Start-Sleep 75; New-Item -ItemType File '_passes.trigger' | Out-Null; Start-Sleep 15"
taskkill /im kyty_emulator-merge.exe /f >nul 2>&1
echo log: _Logs\%STAMP%_passes%1%2%3%4.log
