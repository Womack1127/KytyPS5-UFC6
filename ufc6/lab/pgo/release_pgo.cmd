@echo off
rem One step: the AVX2 + PGO release engine from the current source.
rem   1. instrumented build (build-pgo-gen)   2. train on the fight replay (pgo_train.ps1)
rem   3. optimized build (build-pgo-use)       4. check: the replay matches exactly (mismatch=0)
rem Then: python -I launcher\make_release.py --engine build-pgo-use\kyty_emulator.exe --ver vX.Y
rem The game must be closed (steps 2 and 4 run headless replays). About 30-40 minutes.
setlocal
cd /d "%~dp0"
tasklist /fi "imagename eq kyty_emulator*" 2>nul | find /i "kyty_emulator" >nul && (echo KYTY-RUNNING: close the game first & exit /b 1)
call "%~dp0build_pgo.cmd" gen || (echo FAILED: instrumented build & exit /b 1)
pwsh -NoProfile -File "%~dp0pgo_train.ps1" || (echo FAILED: training & exit /b 1)
call "%~dp0build_pgo.cmd" use || (echo FAILED: optimized build & exit /b 1)
pwsh -NoProfile -File "%~dp0replay.ps1" -Tag pgo_check -Frames 220 -Exe %UFC6_ROOT%\build-pgo-use\kyty_emulator.exe > "%~dp0pgo_check.txt" 2>&1
findstr /c:"mismatch=0 first-drift=none" "%~dp0pgo_check.txt" >nul || (echo FAILED: replay check, see pgo_check.txt & exit /b 1)
echo OK: %UFC6_ROOT%\build-pgo-use\kyty_emulator.exe is the release engine (replay matched).
