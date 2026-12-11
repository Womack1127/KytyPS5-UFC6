@echo off
rem Records your pad (player 1) to bench.pad: start from the launcher, go into an AI vs AI fight, let it run.
rem Wait a few extra seconds after every loading screen, so the replay still lines up when a load runs long.
cd /d "%~dp0"
(
echo KYTY_PAD_RECORD=%~dp0bench.pad
echo KYTY_THREAD_CPU_LOG=1
) > launcher-env.txt
echo Recording pad input to bench.pad. Your saved launcher settings are used.
start "" "%~dp0UFC6-Launcher.exe"
