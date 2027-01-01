@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-batch-bisect (12-07): which new shader stalls the GPU together with tcbatch?
rem All three are blind A/B runs of tcbatch (A/B badge next to PRO, flips every 10 s). Only the shader set changes.
rem S skips a test, Q stops the batch. No Nsight, so a normal PowerShell is fine.
setlocal
cd /d "%~dp0"
set NOTES=_Logs\batch_notes.txt
echo.>> "%NOTES%"
echo ===== bisect batch %date% %time% =====>> "%NOTES%"

set "KYTY_SHADER_REPLACE=%~dp0..\lab\study5\replace"
call :one 1 "both new shaders" "pro native1440 dlaa crowd fullshadows rt01 nozones tcbatch" "Both new shaders (hair eaa2e431 + RT 5f131363) with tcbatch flipping. WATCH: does one letter (A or B) get the big half-second freezes? Note which letter. If the game freezes for good, close it and type what happened." "Start a normal fight in your usual arena and fight about 3 minutes. Quit to the menu, close the game normally."
if errorlevel 2 goto :done
set "KYTY_SHADER_REPLACE=%~dp0..\lab\study21\bisect-hair"
call :one 2 "new hair only" "pro native1440 dlaa crowd fullshadows rt01 nozones tcbatch" "Only the new hair shader (old RT shader). WATCH: same thing - which letter freezes, if any." "Start a normal fight in your usual arena and fight about 3 minutes. Quit to the menu, close the game normally."
if errorlevel 2 goto :done
set "KYTY_SHADER_REPLACE=%~dp0..\lab\study21\bisect-rt"
call :one 3 "new RT only" "pro native1440 dlaa crowd fullshadows rt01 nozones tcbatch" "Only the new RT shader (old hair). WATCH: same thing - which letter freezes, if any." "Start a normal fight in your usual arena and fight about 3 minutes. Quit to the menu, close the game normally."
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
set /p "SEEN=What did you see? (Enter = nothing wrong; say which letter froze): "
echo test %~1 %~2: ended %time% - %SEEN%>> "%NOTES%"
exit /b 0
