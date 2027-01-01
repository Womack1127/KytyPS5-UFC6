@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Builds kyty_emulator the way the UFC 6 work was built: Release, clang-cl, LTO, Ninja, no Qt launcher.
rem Needs Visual Studio 2022 Build Tools, CMake, Ninja, LLVM (clang-cl, lld-link) and glslang. Set LLVM_DIR and
rem GLSLANG_DIR if they are not on PATH. Output: build\kyty_emulator.exe (copy it into ufc6\run as
rem kyty_emulator-merge.exe for the Play-*.cmd scripts).
setlocal
set REPO=%~dp0..
if defined LLVM_DIR set PATH=%LLVM_DIR%\bin;%PATH%
if defined GLSLANG_DIR set PATH=%GLSLANG_DIR%\bin;%PATH%
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cmake -S "%REPO%" -B "%REPO%\build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link -DKYTY_BUILD_LAUNCHER=OFF -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON || exit /b 1
cmake --build "%REPO%\build" --target kyty_emulator -- -j 8 || exit /b 1
