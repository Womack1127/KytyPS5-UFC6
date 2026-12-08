@echo off
rem Test-tracy (12-07): fight with the built-in Tracy client on (--profile), current baseline: tcbatch always on +
rem tctrust + the 58 shaders, native DLAA. Run Capture-tracy.cmd in a second window once the fight has started.
setlocal
cd /d "%~dp0"
set KYTY_THREADCOUNT_BATCH=1
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust tracy
