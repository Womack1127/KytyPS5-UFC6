@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-menu (12-07): the in-game menu. LB+RB+Start (or F9) opens it in the top right corner.
rem D-pad moves, Cross changes, Circle closes. Rows: Arena haze, DLSS preset, the old F9 rows, Quit game.
rem Also the always-on check of the A/B winner: tcbatch ALWAYS ON + tctrust + the 58 shaders (lab\study5\replace).
setlocal
cd /d "%~dp0"
set KYTY_THREADCOUNT_BATCH=1
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust
