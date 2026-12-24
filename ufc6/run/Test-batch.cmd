@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-batch: runs the 12-07 test list one after another (each game is a normal Play-perf run).
rem Before each test it shows what to do and what to watch; after it, type what you saw (saved to _Logs).
rem Run from an ADMIN PowerShell (test 4 uses Nsight). S skips a test, Q stops the batch.
setlocal
cd /d "%~dp0"
set NOTES=_Logs\batch_notes.txt
echo.>> "%NOTES%"
echo ===== batch %date% %time% =====>> "%NOTES%"

call :one 1 "tcbatch" "pro native1440 dlaa crowd fullshadows replace rt01 nozones tcbatch" "Groups the 17 small ba78160c/32fe50a1 dispatches. WATCH: particles, crowd, hair or shorts flickering or popping every 10 seconds."
if errorlevel 2 goto :done
call :one 2 "submit3000" "pro native1440 dlaa crowd fullshadows replace rt01 nozones submit3000" "Submits GPU work every 3000 us instead of 1000. WATCH: controls feeling laggy, or a hitch every 10 seconds."
if errorlevel 2 goto :done
call :one 3 "uploadnarrow" "pro native1440 dlaa crowd fullshadows replace rt01 nozones uploadnarrow" "Lighter barriers around texture and buffer uploads. WATCH: wrong, blurry or flickering textures on fighters or crowd."
if errorlevel 2 goto :done
set "KYTY_SHADER_REPLACE=%~dp0..\lab\study20\replace-20d"
call :one 4 "eaa2e431 nsight" "pro native1440 dlaa crowd fullshadows rt01 nozones nsight" "New hair-binning shader under Nsight. DO: get a close-up of a fighter's face and hair (like the last Nsight close-up) and press F11 ONCE. WATCH: hair strands missing, flickering or popping. If the game freezes on exit, End task kyty_emulator-merge.exe in Task Manager."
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
echo  TEST %~1 of 4: %~2
echo ================================================================
echo  %~4
echo.
echo  Steps: start a normal fight in your usual arena, fight at least
echo  3 minutes, quit to the menu, then close the game normally.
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
