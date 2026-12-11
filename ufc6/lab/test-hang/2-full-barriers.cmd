@echo off
rem Test 2: full barriers everywhere (slow on purpose)
cd /d "%~dp0"
(
echo # Test 2: full barriers everywhere (slow on purpose)
echo KYTY_DEBUG_FULL_BARRIERS=1
) > launcher-env.txt
echo Test 2: full barriers everywhere (slow on purpose)
start "" "%~dp0UFC6-Launcher.exe"
