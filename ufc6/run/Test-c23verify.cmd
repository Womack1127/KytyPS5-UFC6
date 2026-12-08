@echo off
rem Test-c23verify (12-07): cloud-23b menu read-wait cuts with their verify checks (gpu-read-queue VERIFY
rem MISMATCH lines, verify-mismatch= and verify-dirty= counts every 10 s).
setlocal
cd /d "%~dp0"
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust c23verify
