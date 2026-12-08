@echo off
rem Builds the async-queue study copy of the engine: source %UFC6_ROOT%-study3\src, output
rem %UFC6_ROOT%-study3\build. Shares only the compilers with the main tree.
rem study6 variant: no network. FFmpeg from study2's local unpacked copy; FetchContent deps as
rem already populated in the study3 build _deps folder (FETCHCONTENT_FULLY_DISCONNECTED).
set ROOT=%UFC6_ROOT%
set STUDY=%UFC6_ROOT%-study3
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=%ROOT%\llvm\bin;%ROOT%\glslang\bin;%PATH%
cmake -S "%STUDY%\src" -B "%STUDY%\build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link -DKYTY_BUILD_LAUNCHER=OFF -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DFFMPEG_PREBUILT_DIR=%UFC6_ROOT%-study2/build/externals/ffmpeg-local || exit /b 1
cmake --build "%STUDY%\build" --target kyty_emulator -- -j 8 || exit /b 1
