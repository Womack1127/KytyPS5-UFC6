@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-spec3 (12-07): draw speculator with 3 worker thread(s) (KYTY_SPECULATE_THREADS, default 1) and its
rem stats (KYTY_DEBUG_SPEC_STATS: draw-speculator lines, taken vs missed). Same baseline as Test-menu, native DLAA.
rem Run Test-spec1 and Test-spec3 back to back in the same arena and compare.
setlocal
cd /d "%~dp0"
set KYTY_THREADCOUNT_BATCH=1
set KYTY_SPECULATE_THREADS=3
set KYTY_DEBUG_SPEC_STATS=1
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust
