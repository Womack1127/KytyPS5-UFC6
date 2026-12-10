# PGO training: run the instrumented engine (build-pgo-gen) on the fight replay, then merge the raw
# profiles into lab\pgo\kyty.profdata. 220 frames: ends before the frame 225-250 device-lost window
# (a crashed run writes no profile). Game must be closed.
$s    = Join-Path $PSScriptRoot 'replay.ps1'
$raw  = Join-Path $PSScriptRoot 'raw'
$prof = Join-Path $PSScriptRoot 'kyty.profdata'
$pd   = Join-Path $PSScriptRoot 'bin\llvm-profdata.exe'
if (Get-Process kyty_emulator* -ErrorAction SilentlyContinue) { "KYTY-RUNNING"; exit 1 }
New-Item -ItemType Directory -Force $raw | Out-Null
Remove-Item "$raw\*.profraw" -ErrorAction SilentlyContinue
& $s -Tag pgo_train -Frames 220 -Exe <repo>\build-pgo-gen\kyty_emulator.exe -Extra "LLVM_PROFILE_FILE=$raw\kyty-%p.profraw" |
    Select-String 'EXIT_CODE|frame-replay: done'
$files = @(Get-ChildItem "$raw\*.profraw" | Where-Object Length -gt 0)
if ($files.Count -eq 0) { "PROFILE-EMPTY: the training replay wrote no data"; exit 1 }
$files | ForEach-Object { "{0} {1:N0} KB" -f $_.Name, ($_.Length / 1KB) }
& $pd merge -o $prof $files.FullName
if ($LASTEXITCODE -ne 0) { "MERGE-FAILED"; exit 1 }
& $pd show $prof | Select-String 'Total functions'
