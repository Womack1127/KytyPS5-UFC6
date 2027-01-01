@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Record-capture (12-07): cloud-25 frame capture. In a fight, F9 (or LB+RB+Start) > Frame capture > Enter
rem records the next 600 frames into run\_captures\<date_time> for offline replay.
setlocal
cd /d "%~dp0"
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust capture
