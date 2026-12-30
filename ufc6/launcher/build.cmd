@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Builds the UFC 6 launcher: core.c is the cheat backend (C), launch.c the launcher backend (C),
rem ui.cpp the native Win32 + GDI+ interface (C++).
rem   build.cmd           UFC6-Launcher.exe, the public build (files beside it, own settings, cheats start off)
rem   build.cmd local     UFC6-Launcher.exe plus the local-only cheats (shop unlock): the user's PC only, never for a release
rem   build.cmd private   UFC6-Cheats.exe, the developer build (fixed dev paths, engine choice, X20 helper)
rem   build.cmd test      also the stand-in game for the end-to-end test (then: pwsh -File e2e.ps1)
rem Tables first, when the game file is given:  python -I gen_table.py "<game folder>\eboot.bin"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
set DEF=/DUFC6_PUBLIC
set OUT=UFC6-Launcher.exe
if /i "%1"=="private" (set DEF=& set OUT=UFC6-Cheats.exe)
if /i "%1"=="local" set DEF=/DUFC6_PUBLIC /DUFC6_LOCAL
rem app.ico comes from makeicon.py (python -I makeicon.py; rerun only to change the icon), the name from brand.h
rc /nologo app.rc || exit /b 1
cl /nologo /O2 /W3 /MT /DUNICODE /D_UNICODE %DEF% core.c launch.c ui.cpp app.res /Fe:%OUT% /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /DEPENDENTLOADFLAG:0x800 user32.lib gdi32.lib advapi32.lib shell32.lib ole32.lib comdlg32.lib dxgi.lib dwmapi.lib gdiplus.lib urlmon.lib winhttp.lib || exit /b 1
if not "%1"=="test" exit /b 0
if not exist e2e mkdir e2e
cl /nologo /O1 /W3 /MT /DUNICODE /D_UNICODE fakegame.c /Fo:e2e\fakegame.obj /Fe:"e2e\UFC 6.exe" || exit /b 1
