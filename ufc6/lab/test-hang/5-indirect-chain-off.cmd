@echo off
rem Test 5: indirect dispatches in chains off
cd /d "%~dp0"
(
echo # Test 5: indirect dispatches in chains off
echo KYTY_INDIRECT_IN_CHAIN=0
) > launcher-env.txt
echo Test 5: indirect dispatches in chains off
start "" "%~dp0UFC6-Launcher.exe"
