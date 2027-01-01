@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-c23gfx (12-07): c23 on in both halves; the blind A/B toggles only the graphics-queue deferral
rem (KYTY_DEFER_READS_V2_GFX), which the verify run 141757 suspects of slowing fights.
setlocal
cd /d "%~dp0"
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust c23gfx
