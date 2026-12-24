@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-c23 (12-07): cloud-23b menu read-wait cuts, blind A/B in the main menu (on and off swap every 10 s).
setlocal
cd /d "%~dp0"
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust c23
