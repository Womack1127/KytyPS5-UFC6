param([string]$Tag, [string]$CaptureDir = "<repo>\run\_captures\20261207_154047", [string]$Unset = "", [string]$Set = "", [int]$Frames = 60, [int]$TimeoutSec = 150)
if (Get-Process kyty_emulator* -ErrorAction SilentlyContinue) { Write-Output "GAME-RUNNING"; exit 1 }
$extra = @{}
foreach ($kv in ($Set -split "," | Where-Object { $_ })) { $pair = $kv -split "=", 2; $extra[$pair[0]] = $pair[1] }
foreach ($k in ($Unset -split ',' | Where-Object { $_ })) { $extra[$k] = "" }
$job = Start-Job -ScriptBlock { param($t, $e, $f, $c) & "<repo>\lab\replay\run_replay.ps1" -CaptureDir $c -Tag $t -Frames $f -ExtraEnv $e } -ArgumentList $Tag, $extra, $Frames, $CaptureDir
if (-not (Wait-Job $job -Timeout $TimeoutSec)) {
    Get-Process kyty_replay_bench -ErrorAction SilentlyContinue | Stop-Process -Force
    Write-Output "TIMEOUT: stopped the replay after $TimeoutSec s"
}
Receive-Job $job -ErrorAction SilentlyContinue | Select-Object -Last 15
