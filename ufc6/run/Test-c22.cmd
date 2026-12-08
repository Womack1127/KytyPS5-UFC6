@echo off
rem Test-c22 (12-07): Gemini cloud-22's five command-thread cuts, blind A/B (one letter has them on).
setlocal
cd /d "%~dp0"
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust c22
