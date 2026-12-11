@echo off
rem Hands-free bench: replays bench.pad in place of your pad and logs per-thread CPU every 5 s.
rem Click PLAY in the launcher, then don't touch the pad. Close the game when the fight has run a while.
cd /d "%~dp0"
if not exist bench.pad (echo No bench.pad yet: run 6-pad-record.cmd first.& pause & exit /b 1)
(
echo KYTY_PAD_PLAY=%~dp0bench.pad
echo KYTY_THREAD_CPU_LOG=1
if not "%~1"=="" echo %~1
) > launcher-env.txt
echo Bench run: replaying bench.pad. Extra switch: %~1
start "" "%~dp0UFC6-Launcher.exe"
