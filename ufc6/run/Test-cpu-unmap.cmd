@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-cpu-unmap (12-07): blind A/B of the narrow unmap drain (KYTY_UNMAP_DRAIN_NEEDED) on top of
rem the new baseline (tcbatch always on + tctrust + the 58 shaders). Last tried 12-06 when the GPU gap was
rem 1.0-1.2 ms/f (neutral); the gap is 3-5 ms/f now.
setlocal
cd /d "%~dp0"
set KYTY_THREADCOUNT_BATCH=1
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust unmap
