@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-batch-bisect2 (12-07): tcbatch ALWAYS ON (like the failed Daily check), no A/B switching. Does the freeze come back, and with which new shader?
rem Test 1 repeats the failed Daily check. Tests 2 and 3 have one new shader each.
rem S skips a test, Q stops the batch. No Nsight, so a normal PowerShell is fine.
setlocal
cd /d "%~dp0"
set NOTES=_Logs\batch_notes.txt
echo.>> "%NOTES%"
echo ===== bisect2 batch (tcbatch always on) %date% %time% =====>> "%NOTES%"

set KYTY_THREADCOUNT_BATCH=1
set "KYTY_SHADER_REPLACE=%~dp0..\lab\study21\replace-night"
call :one 1 "both new shaders" "pro native1440 dlaa crowd fullshadows rt01 nozones" "Both new shaders (hair eaa2e431 + RT 5f131363), tcbatch always on: a repeat of the failed Daily check. No A/B badge this time. WATCH: half-second freezes every few frames once the fight starts. If the half-second freezes start, stop fighting and close the game window (backing out to the menu crashed last time), then type froze. " "Start a normal fight in your usual arena and fight about 2 minutes. Quit to the menu, close the game normally."
if errorlevel 2 goto :done
set "KYTY_SHADER_REPLACE=%~dp0..\lab\study21\bisect-hair"
call :one 2 "new hair only" "pro native1440 dlaa crowd fullshadows rt01 nozones" "Only the new hair shader (old RT shader), tcbatch always on. WATCH: the same freezes. If the half-second freezes start, stop fighting and close the game window (backing out to the menu crashed last time), then type froze. " "Start a normal fight in your usual arena and fight about 2 minutes. Quit to the menu, close the game normally."
if errorlevel 2 goto :done
set "KYTY_SHADER_REPLACE=%~dp0..\lab\study21\bisect-rt"
call :one 3 "new RT only" "pro native1440 dlaa crowd fullshadows rt01 nozones" "Only the new RT shader (old hair), tcbatch always on. WATCH: the same freezes. If the half-second freezes start, stop fighting and close the game window (backing out to the menu crashed last time), then type froze. " "Start a normal fight in your usual arena and fight about 2 minutes. Quit to the menu, close the game normally."
set KYTY_SHADER_REPLACE=
set KYTY_THREADCOUNT_BATCH=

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
