@echo off
rem PGO + AVX2 engine builds in their own folders (the normal build\ is untouched).
rem   build_pgo.cmd gen   -> build-pgo-gen\kyty_emulator.exe (instrumented; run it with LLVM_PROFILE_FILE set)
rem   build_pgo.cmd use   -> build-pgo-use\kyty_emulator.exe (optimized with lab\pgo\kyty.profdata)
rem Same compiler, options and pinned shader-cache key as build.cmd.
set ROOT=%UFC6_ROOT%
set ROOTF=%UFC6_ROOT%
set KEY=8e3967047e0f4096af03b58cdfc618af5556b2e7c4a4aed5884e22d1fbef42de
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=%ROOT%\llvm\bin;%ROOT%\glslang\bin;%PATH%
if /i "%1"=="gen" (
  set OUT=%ROOT%\build-pgo-gen
  set PGO=-fprofile-instr-generate
  set LNK=%ROOTF%/llvm/lib/clang/19/lib/windows/clang_rt.profile-x86_64.lib %ROOTF%/lab/pgo/pgo_flush.obj
  clang-cl /nologo /c /O2 -MD /Fo%ROOT%\lab\pgo\pgo_flush.obj %ROOT%\lab\pgo\pgo_flush.cpp || exit /b 1
) else if /i "%1"=="use" (
  set OUT=%ROOT%\build-pgo-use
  set PGO=-fprofile-instr-use=%ROOTF%/lab/pgo/kyty.profdata -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin
  set LNK=
) else (
  echo usage: build_pgo.cmd gen^|use
  exit /b 1
)
cmake -S "%ROOT%\src" -B "%OUT%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link -DKYTY_BUILD_LAUNCHER=OFF -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON -DKYTY_SHADER_CACHE_KEY=%KEY% "-DCMAKE_C_FLAGS=/DWIN32 /D_WINDOWS /arch:AVX2 %PGO%" "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /arch:AVX2 %PGO%" "-DCMAKE_EXE_LINKER_FLAGS=%LNK%" || exit /b 1
cmake --build "%OUT%" --target kyty_emulator -- -j 14 || exit /b 1
