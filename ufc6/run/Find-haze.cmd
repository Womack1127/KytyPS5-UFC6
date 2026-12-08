@echo off
rem Find-haze (12-07): a normal Play-perf fight with live shader hiding (KYTY_DEBUG_SKIP_SHADERS_LIVE) and
rem shader-activity logging, to find the shaders that draw the arena smoke/haze. Once in the fight, run
rem Find-haze.ps1 in a second PowerShell window; it hides half of the shaders at a time and asks.
setlocal
cd /d "%~dp0"
if exist "_skip_live.txt" del "_skip_live.txt"
set KYTY_DEBUG_SHADER_ACTIVITY=1
set "KYTY_DEBUG_SKIP_SHADERS_LIVE=%~dp0_skip_live.txt"
call Play-perf.cmd pro native1440 dlaa crowd fullshadows replace rt01 nozones
if exist "_skip_live.txt" del "_skip_live.txt"
