@echo off
rem Test 1: normal switches (control; make the hang dump here)
cd /d "%~dp0"
del launcher-env.txt 2>nul
echo Test 1: normal switches (control; make the hang dump here)
start "" "%~dp0UFC6-Launcher.exe"
