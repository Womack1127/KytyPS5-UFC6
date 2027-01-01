# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# Compares the A/B feature on vs off in one Play-perf A/B log (the "ab frame <ns> <state>" lines).
# Usage: .\ab-summary.ps1 [log]   (default: the newest _Logs\*_ab-*.log)
# Frames in the first second of each phase are left out (the switch settles). "Pairs" compares
# each on phase with the off phase before it, so content that changes over the fight cancels out.
param([string]$Log, [double]$SkipSeconds = 1.0, [double]$MaxFrameMs = 250, [double]$MenuFps = 90)
if (-not $Log) { $Log = (Get-ChildItem "$PSScriptRoot\_Logs\*_ab-*.log" | Sort-Object LastWriteTime | Select-Object -Last 1).FullName }
Write-Output "log: $Log"
$phases = [System.Collections.Generic.List[object]]::new()
$cur = $null; $last = 0L
# Shared read: works while the game still writes the log.
$reader = [System.IO.StreamReader]::new([System.IO.FileStream]::new($Log, 'Open', 'Read', 'ReadWrite'))
while ($null -ne ($line = $reader.ReadLine())) {
    if (-not $line.StartsWith('ab frame ')) { continue }
    $p = $line.Split(' '); $t = [int64]$p[2]; $s = [int]$p[3]
    if ($null -eq $cur -or $cur.State -ne $s) {
        $cur = [pscustomobject]@{ State = $s; Start = $t; Ms = [System.Collections.Generic.List[double]]::new() }
        $phases.Add($cur)
    } elseif (($t - $cur.Start) / 1e9 -ge $SkipSeconds) {
        $ms = ($t - $last) / 1e6
        if ($ms -le $MaxFrameMs) { $cur.Ms.Add($ms) }
    }
    $last = $t
}
$reader.Dispose()
function Stats($ms) {
    if ($ms.Count -eq 0) { return $null }
    $sorted = $ms | Sort-Object; $sum = ($ms | Measure-Object -Sum).Sum
    [pscustomobject]@{ Frames = $ms.Count; Fps = [math]::Round(1000 * $ms.Count / $sum, 1)
        P50 = [math]::Round($sorted[[int](0.50 * ($sorted.Count - 1))], 1)
        P95 = [math]::Round($sorted[[int](0.95 * ($sorted.Count - 1))], 1)
        P99 = [math]::Round($sorted[[int](0.99 * ($sorted.Count - 1))], 1)
        # Smoothness: frames over 20 ms (a missed 60 Hz frame) and the mean change from one frame to the next.
        Slow = [math]::Round(100 * @($ms | Where-Object { $_ -gt 20 }).Count / $ms.Count, 2)
        Jitter = [math]::Round(((1..($ms.Count - 1) | ForEach-Object { [math]::Abs($ms[$_] - $ms[$_ - 1]) }) | Measure-Object -Average).Average, 2) }
}
$full = $phases | Where-Object { $_.Ms.Count -ge 30 -and (Stats $_.Ms).Fps -le $MenuFps }
foreach ($state in 1, 0) {
    $all = [System.Collections.Generic.List[double]]::new()
    $full | Where-Object State -eq $state | ForEach-Object { $all.AddRange($_.Ms) }
    $st = Stats $all
    $name = if ($state) { 'ON ' } else { 'OFF' }
    if ($st) { Write-Output ("{0}  phases={1,3}  frames={2,6}  fps={3,6}  p50={4,5} ms  p95={5,5} ms  p99={6,5} ms  >20ms={7,5}%  jitter={8,5} ms" -f $name, @($full | Where-Object State -eq $state).Count, $st.Frames, $st.Fps, $st.P50, $st.P95, $st.P99, $st.Slow, $st.Jitter) }
}
# Paired: each ON phase against the mean of the OFF phases on either side of it (content that
# changes over the fight cancels out). Phases above $MenuFps (menus, loading) are left out.
$fps = @($phases | ForEach-Object { $st = Stats $_.Ms; if ($st -and $_.Ms.Count -ge 30) { $st.Fps } else { $null } })
$diffs = [System.Collections.Generic.List[double]]::new()
for ($i = 0; $i -lt $phases.Count; $i++) {
    if ($phases[$i].State -ne 1 -or $null -eq $fps[$i] -or $fps[$i] -gt $MenuFps) { continue }
    $near = @(($i - 1), ($i + 1) | Where-Object { $_ -ge 0 -and $_ -lt $phases.Count -and $null -ne $fps[$_] -and $fps[$_] -le $MenuFps } | ForEach-Object { $fps[$_] })
    if ($near.Count) { $diffs.Add($fps[$i] - ($near | Measure-Object -Average).Average) }
}
if ($diffs.Count) {
    $sorted = $diffs | Sort-Object
    Write-Output ("pairs: ON faster in {0} of {1}, median {2:+0.0;-0.0} fps, mean {3:+0.0;-0.0} fps (phases under {4} fps)" -f @($diffs | Where-Object { $_ -gt 0 }).Count, $diffs.Count, $sorted[[int](($sorted.Count - 1) / 2)], ($diffs | Measure-Object -Average).Average, $MenuFps)
}
