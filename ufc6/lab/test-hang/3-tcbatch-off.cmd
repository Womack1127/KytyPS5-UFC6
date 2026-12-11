@echo off
rem Test 3: thread-count batch off
cd /d "%~dp0"
(
echo # Test 3: thread-count batch off
echo KYTY_THREADCOUNT_BATCH=0
echo KYTY_THREADCOUNT_BATCH_TRUST_CHAIN=0
) > launcher-env.txt
echo Test 3: thread-count batch off
start "" "%~dp0UFC6-Launcher.exe"
