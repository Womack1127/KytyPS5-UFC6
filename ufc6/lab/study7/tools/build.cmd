@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set S=%UFC6_ROOT%-study2
"%UFC6_ROOT%\llvm\bin\clang-cl.exe" /nologo /O2 /std:c++20 /EHsc /MD -fuse-ld=lld -flto -I %S%\src\3rdparty\SPIRV-Tools\include "%~dp0spvas.cpp" /Fe:"%~dp0spvas.exe" /Fo:"%~dp0spvas.obj" /link %S%\build\3rdparty\SPIRV-Tools\source\SPIRV-Tools.lib
