@echo off
rem Test-cpu-asyncfix (12-07): blind A/B of the second compute queue on 4 narrow shaders with the
rem device-lost fix (KYTY_ASYNC_QUEUE, never run since the fix). Riskiest: may lose the device.
setlocal
cd /d "%~dp0"
set KYTY_THREADCOUNT_BATCH=1
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust asyncfix
