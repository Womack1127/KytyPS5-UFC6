@echo off
rem KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
rem Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
rem Test-tctrust-freeze (12-07): the exact setup that froze twice (tcbatch ALWAYS ON + the 53-shader set
rem lab\study21\replace-night), now with KYTY_THREADCOUNT_BATCH_TRUST_CHAIN=1 (the 17x chains batched again).
setlocal
cd /d "%~dp0"
set KYTY_THREADCOUNT_BATCH=1
set "KYTY_SHADER_REPLACE=%~dp0..\lab\study21\replace-night"
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones tctrust
