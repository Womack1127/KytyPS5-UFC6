@echo off
rem Record-capture (12-07): cloud-25 frame capture. In a fight, F9 (or LB+RB+Start) > Frame capture > Enter
rem records the next 600 frames into run\_captures\<date_time> for offline replay.
setlocal
cd /d "%~dp0"
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust capture
