# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# In-run A/B for Play-perf.cmd: while the emulator runs, the A/B feature is off for one period
# (flag file present), then on for one period, and so on. The engine marks every frame
# "ab frame <ns> <1 on|0 off>"; ab-summary.ps1 compares the two states.
param([string]$Flag, [int]$Seconds = 10, [string]$Process = 'kyty_emulator-merge')
Remove-Item $Flag -ErrorAction SilentlyContinue
# Wait for the emulator to start (up to 60 s).
for ($i = 0; $i -lt 60 -and -not (Get-Process $Process -ErrorAction SilentlyContinue); $i++) { Start-Sleep 1 }
$off = $false
while (Get-Process $Process -ErrorAction SilentlyContinue) {
    Start-Sleep $Seconds
    $off = -not $off
    if ($off) { New-Item -ItemType File $Flag -Force | Out-Null } else { Remove-Item $Flag -ErrorAction SilentlyContinue }
}
Remove-Item $Flag -ErrorAction SilentlyContinue
