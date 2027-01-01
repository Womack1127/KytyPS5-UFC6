@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-shaders-20bc (12-07): Play-perf with lab\study21\replace-20bc = study5\replace + 5 new shaders:
rem skin fix 2398a94b + 72122c80 (cloud-20b), wave64 935361a7 + d50a4cc1 (cloud-20c turn 2), 8ea8643a (20c turn 1).
rem Extra words are passed to Play-perf (e.g. nohaze). No ON/OFF switching.
setlocal
cd /d "%~dp0"
set "KYTY_SHADER_REPLACE=%~dp0..\lab\study21\replace-20bc"
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones %*
