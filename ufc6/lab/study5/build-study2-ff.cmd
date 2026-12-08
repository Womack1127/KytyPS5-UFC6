@echo off
rem build-study2.cmd with the FFmpeg package path preset (the copy has no git metadata).
set ROOT=%UFC6_ROOT%
set STUDY=%UFC6_ROOT%-study2
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=%ROOT%\llvm\bin;%ROOT%\glslang\bin;%PATH%
cmake -S "%STUDY%\src" -B "%STUDY%\build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link -DKYTY_BUILD_LAUNCHER=OFF -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON -DFFMPEG_PREBUILT_DIR=%STUDY%\build\externals\ffmpeg-local || exit /b 1
cmake --build "%STUDY%\build" --target kyty_emulator -- -j 8 || exit /b 1
