@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
"%UFC6_ROOT%\llvm\bin\clang-cl.exe" /nologo /O2 /std:c++20 /EHsc -I %UFC6_ROOT%-study2\src\3rdparty\Vulkan-Headers\include "%~dp0lightbench.cpp" /Fe:"%~dp0lightbench.exe" /Fo:"%~dp0lightbench.obj"
