@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem White-screen check: Verify-white.cmd <launches> [ranges|base|plus] [full|win] [sync]  (plus: 1080p+ 1944x1096, else native 1080p)
rem Each launch: test engine windowed at native 1080p, 75 s on the main menu, a screenshot, the game closed.
rem "ranges" sets KYTY_GPU_WRITE_RANGES=1. Results: _Logs\verify_<time>_<n>.png and a white score per shot
rem (share of near-white pixels in the right half of the window, where the 3D background is).
setlocal enabledelayedexpansion
cd /d "%~dp0"
set DISP=8BB59807
if "%2"=="plus" set DISP=67CB9807
powershell -NoProfile -Command "(Get-Content -Raw 'portheon-patch.json').Replace('488D15AFBF9807','488D15%DISP%') | Set-Content -NoNewline -Encoding ascii '_verify-patch.json'"
set KYTY_GPU_ZONES=1
set KYTY_TRINITY_MODE=0
set KYTY_BDA_ZERO_PAGE=0
set KYTY_VIDEO_OUT_FHD=1
set KYTY_DEBUG_SKIP_SHADERS=f09e3f823e353e6f
set KYTY_READBACK_QUEUE=1
set KYTY_UNMAP_SKIP_DRAIN=1
set KYTY_STAGING_DEVICE=1
set KYTY_SUBMIT_MIN_INTERVAL_US=1000
if "%2"=="ranges" set KYTY_GPU_WRITE_RANGES=1
set ASYNC=true
if "%4"=="sync" set ASYNC=false
set SCREEN=--screen-width 1920 --screen-height 1080
if "%3"=="full" set SCREEN=--screen-width 2560 --screen-height 1440 --fullscreen
for /l %%i in (1,1,%1) do (
  for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss"') do set STAMP=%%t
  start "" /b kyty_emulator-merge.exe --game "%UFC6_GAME%" %SCREEN% --present-mode Mailbox --console-language 18 --user-name Player --redzone --hide-cursor --no-splash --dualsense-fix --perf-overlay false --gpu-frames-ahead 1 --async-pipelines !ASYNC! --trophy-notifications false --game-patch "%~dp0_verify-patch.json" --vblank-frequency 120 > "_Logs\!STAMP!_verify%2%3%4.log" 2>&1
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0shot-white.ps1" "_Logs\verify_!STAMP!_%2%3%4.png"
  taskkill /im kyty_emulator-merge.exe /f >nul 2>&1
  powershell -NoProfile -Command "while (Get-Process kyty_emulator-merge -ErrorAction SilentlyContinue) { Start-Sleep 1 }"
)
