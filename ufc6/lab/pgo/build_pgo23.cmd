@echo off
rem v1.3 PGO + AVX2 engine with the v1.3 toolchain (LLVM 23.1.7, llvm-23\), same options as build-v13.cmd.
rem   build_pgo23.cmd gen -> build-pgo23-gen\kyty_emulator.exe (instrumented; run it with LLVM_PROFILE_FILE set)
rem   build_pgo23.cmd use -> build-pgo23-use\kyty_emulator.exe (optimized with lab\pgo\kyty23.profdata)
rem No shader-cache-key pin: the key is computed from the sources, as in build-v13.cmd.
set ROOT=%UFC6_ROOT%
set ROOTF=%UFC6_ROOT%
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=%ROOT%\llvm-23\bin;%ROOT%\glslang\bin;%PATH%
for /d %%d in ("%ROOT%\llvm-23\lib\clang\*") do set CLANGVER=%%~nxd
if /i "%1"=="gen" (
  set OUT=%ROOT%\build-pgo23-gen
  set PGO=-fprofile-instr-generate
  set LNK=%ROOTF%/llvm-23/lib/clang/%CLANGVER%/lib/windows/clang_rt.profile-x86_64.lib %ROOTF%/lab/pgo/pgo_flush23.obj
  clang-cl /nologo /c /O2 -MD /Fo%ROOT%\lab\pgo\pgo_flush23.obj %ROOT%\lab\pgo\pgo_flush.cpp || exit /b 1
) else if /i "%1"=="use" (
  set OUT=%ROOT%\build-pgo23-use
  set PGO=-fprofile-instr-use=%ROOTF%/lab/pgo/kyty23.profdata -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin
  set LNK=
) else (
  echo usage: build_pgo23.cmd gen^|use
  exit /b 1
)
cmake -S "%ROOT%\src" -B "%OUT%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link -DKYTY_BUILD_LAUNCHER=OFF -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON "-DCMAKE_C_FLAGS=/DWIN32 /D_WINDOWS /arch:AVX2 %PGO%" "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /arch:AVX2 %PGO%" "-DCMAKE_EXE_LINKER_FLAGS=%LNK%" || exit /b 1
cmake --build "%OUT%" --target kyty_emulator -- -j 8 || exit /b 1
