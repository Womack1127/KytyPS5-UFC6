@echo off
rem Capture-tracy (12-07): records 20 s from the running game's Tracy client into _Logs (needs Test-tracy.cmd).
setlocal
cd /d "%~dp0"
for /f %%t in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMdd_HHmmss"') do set STAMP=%%t
"%~dp0..\lab\tracy-0.14.1\tracy-capture.exe" -a 127.0.0.1 -s 20 -o "%~dp0_Logs\%STAMP%_tracy_fight.tracy"
echo Saved _Logs\%STAMP%_tracy_fight.tracy
