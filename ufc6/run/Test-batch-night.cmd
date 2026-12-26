@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-batch-night (12-07): three tests in a row. Each game is a normal Play-perf run.
rem Before each test it shows what to do and what to watch; after it, type what you saw (saved to _Logs).
rem S skips a test, Q stops the batch. No Nsight, so a normal PowerShell is fine.
setlocal
cd /d "%~dp0"
set NOTES=_Logs\batch_notes.txt
echo.>> "%NOTES%"
echo ===== night batch %date% %time% =====>> "%NOTES%"

call :one 1 "submit3000" "pro native1440 dlaa crowd fullshadows replace rt01 nozones submit3000" "Confirmation run: GPU work submitted every 3000 us instead of 1000 (last time jitter was better with it ON). WATCH: does one half feel smoother? Controls laggy? A hitch every 10 seconds?" "Start a normal fight in your usual arena and fight about 6 minutes straight through (it flips ON/OFF every 10 s). Quit to the menu, close the game normally."
if errorlevel 2 goto :done
call :one 2 "tcbatch" "pro native1440 dlaa crowd fullshadows replace rt01 nozones tcbatch" "Second run of the fixed tcbatch (groups 17 small dispatches; first run: better fps and jitter, worse 1-in-100 spikes). WATCH: particles, crowd, hair or shorts flickering every 10 s; any crash." "Start a normal fight in your usual arena and fight about 6 minutes straight through. Quit to the menu, close the game normally."
if errorlevel 2 goto :done
set "KYTY_SHADER_REPLACE=%~dp0..\lab\study21\replace-night"
call :one 3 "install candidate" "pro native1440 dlaa crowd fullshadows rt01 nozones" "The set I want to install: new hair shader (eaa2e431) + new RT shader (5f131363). No ON/OFF switching. WATCH: hair strands missing or flickering, RT shadows or reflections wrong, in the main menu AND the fight." "Look at the main menu Max Holloway close-up for about 20 s, then start a normal fight and fight about 3 minutes, get close to a fighter's hair once. Quit to the menu, close the game normally."
set KYTY_SHADER_REPLACE=

:done
echo ===== end %date% %time% =====>> "%NOTES%"
echo.
echo Batch finished. Tell Claude "batch done".
pause
goto :eof

:one
cls
echo ================================================================
echo  TEST %~1 of 3: %~2
echo ================================================================
echo  %~4
echo.
echo  Steps: %~5
echo ================================================================
tasklist /fi "imagename eq kyty_emulator-merge.exe" | find /i "kyty" >nul && (echo The game is already running. Close it first. & pause & exit /b 2)
tasklist /fi "imagename eq kyty_emulator.exe" | find /i "kyty" >nul && (echo The game is already running. Close it first. & pause & exit /b 2)
choice /c RSQ /m "R = run this test, S = skip it, Q = stop the batch"
if errorlevel 3 exit /b 2
if errorlevel 2 (echo test %~1 %~2: SKIPPED>> "%NOTES%" & exit /b 0)
echo test %~1 %~2: started %time%>> "%NOTES%"
cmd /c call Play-perf.cmd %~3
echo.
set "SEEN=nothing wrong"
set /p "SEEN=What did you see? (Enter = nothing wrong): "
echo test %~1 %~2: ended %time% - %SEEN%>> "%NOTES%"
exit /b 0
