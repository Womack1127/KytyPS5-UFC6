@echo off
rem Test-c22verify (12-07): Gemini cloud-22's five cuts with every verify check on. Slow on purpose: it runs the
rem fast and the slow path and logs any difference (verify-diff=, 'verify:' lines). Correctness, not fps.
setlocal
cd /d "%~dp0"
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust c22verify
