# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# Find-haze (12-07): finds the pixel shaders that draw the arena smoke/haze. Run it in a second PowerShell
# window while Find-haze.cmd's fight is on screen. Each step hides a group of shaders (the game re-reads
# _skip_live.txt twice a second); look at the game, come back, answer y or n. Result: _Logs\haze_found.txt.
param([string]$Log)
$live = "$PSScriptRoot\_skip_live.txt"
if (-not $Log) { $Log = (Get-ChildItem "$PSScriptRoot\_Logs\*_perf*.log" | Sort-Object LastWriteTime | Select-Object -Last 1).FullName }
$reader = [System.IO.StreamReader]::new([System.IO.FileStream]::new($Log, 'Open', 'Read', 'ReadWrite'))
$text = $reader.ReadToEnd(); $reader.Dispose()
$all = @([regex]::Matches($text, 'shader-active t=\S+ ps ([0-9a-f]{16})') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
if ($all.Count -eq 0) { Write-Output "No shader list in $Log - was the game started with Find-haze.cmd?"; exit 1 }
Write-Output "log: $Log`n$($all.Count) pixel shaders seen so far."
function Ask($q) { do { $a = (Read-Host "$q (y/n)").Trim().ToLower() } until ($a -in 'y', 'n'); $a -eq 'y' }
function Hide($list) { Set-Content -Path $live -Value ($list -join ',') -Encoding ascii }
$found = @()
do {
    $cand = @($all | Where-Object { $found -notcontains $_ })
    while ($cand.Count -gt 1) {
        # The game reads at most 4 KB of the file (~230 hashes), so big sets go in groups of up to 220.
        $n = [math]::Min([math]::Ceiling($cand.Count / 2), 220 - $found.Count)
        $group = @($cand[0..($n - 1)])
        Hide ($found + $group)
        Write-Output "`nNow hiding $($group.Count) of $($cand.Count) candidates. Alt-Tab to the game and look for 3 seconds (other things may vanish too)."
        if (Ask 'Is the smoke/haze GONE or clearly LESS?') { $cand = $group } else { $cand = @($cand | Where-Object { $group -notcontains $_ }) }
    }
    Hide ($found + $cand)
    Write-Output "`nNow hiding only: $($found + $cand -join ', ')"
    if (-not (Ask 'Check the game: is the smoke/haze gone or clearly less than with nothing hidden?')) {
        Write-Output 'Then it is not drawn by one pixel shader alone. Stopping here; tell Claude.'
        break
    }
    $found += $cand
    Set-Content -Path "$PSScriptRoot\_Logs\haze_found.txt" -Value ($found -join ',') -Encoding ascii
    Write-Output "Found $cand (saved to _Logs\haze_found.txt)."
} while (Ask 'Is any smoke or haze still left?')
Write-Output "`nResult: $($found -join ',')`nKeep the game running a moment to look at it, then close it normally. Tell Claude the result."
