@echo off
rem Test 4: compute chain off
cd /d "%~dp0"
(
echo # Test 4: compute chain off
echo KYTY_COMPUTE_CHAIN=0
) > launcher-env.txt
echo Test 4: compute chain off
start "" "%~dp0UFC6-Launcher.exe"
