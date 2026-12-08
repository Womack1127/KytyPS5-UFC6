@echo off
rem Test-menu-dirtyreads (12-07, cloud-23): the main menu with KYTY_DEBUG_DIRTY_GPU_READS=200: the first 200
rem command-thread reads of GPU-written memory print the shader being prepared plus the host call stack
rem ('dirty-gpu-read:' lines). Symbols come from build\kyty_emulator.pdb (do not rebuild before this run).
setlocal
cd /d "%~dp0"
set KYTY_DEBUG_DIRTY_GPU_READS=200
call Play-perf.cmd pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust
