@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Builds the backend alone with a console main and runs its self-check. Exit code 0 = passed.
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /W4 /MT /DUNICODE /D_UNICODE /DCORE_TEST_MAIN core.c /Fe:core-test.exe /link user32.lib advapi32.lib || exit /b 1
"%~dp0core-test.exe"
echo self-check exit code %errorlevel%
