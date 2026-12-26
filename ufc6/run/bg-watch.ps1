# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

param(
    [Parameter(Mandatory=$true)][string]$Out,
    [Parameter(Mandatory=$true)][string]$StopFlag,
    [int]$IntervalSec = 10,
    [double]$MinCpuPct = 1.0
)

$ErrorActionPreference = "SilentlyContinue"
$cores = [Environment]::ProcessorCount
if ($cores -lt 1) { $cores = 1 }

"timestamp,kind,name,cpu_pct,ram_mb,vram_mb" | Set-Content -Path $Out -Encoding ascii

function Get-CpuSnap {
    $map = @{}
    foreach ($p in (Get-Process)) {
        try {
            $t = $p.TotalProcessorTime.TotalSeconds
            $map[$p.Id] = [PSCustomObject]@{
                Name = $p.ProcessName
                Cpu  = $t
                Ram  = [math]::Round($p.WorkingSet64 / 1MB, 1)
            }
        } catch {}
    }
    return $map
}

$prev = Get-CpuSnap
$prevTime = Get-Date

while (-not (Test-Path $StopFlag)) {
    for ($s = 0; $s -lt $IntervalSec; $s++) {
        if (Test-Path $StopFlag) { break }
        Start-Sleep -Seconds 1
    }
    if (Test-Path $StopFlag) { break }

    $now = Get-Date
    $dt = ($now - $prevTime).TotalSeconds
    if ($dt -lt 0.5) { $dt = 0.5 }
    $ts = $now.ToString("yyyy-MM-dd HH:mm:ss")

    $curr = Get-CpuSnap
    $cpuList = @()
    foreach ($id in $curr.Keys) {
        $c = $curr[$id]
        if ($c.Name -match "^(Idle|System|kyty_emulator)") { continue }
        $prevCpu = if ($prev.ContainsKey($id)) { $prev[$id].Cpu } else { 0.0 }
        $delta = $c.Cpu - $prevCpu
        if ($delta -lt 0) { continue }
        $pct = [math]::Round(($delta / ($dt * $cores)) * 100.0, 2)
        if ($pct -ge $MinCpuPct) {
            $cpuList += [PSCustomObject]@{ Name = $c.Name; Pct = $pct; Ram = $c.Ram }
        }
    }

    $lines = @()
    foreach ($item in ($cpuList | Sort-Object Pct -Descending | Select-Object -First 5)) {
        $lines += "$ts,cpu,$($item.Name),$($item.Pct),$($item.Ram),0"
    }

    $gpuOut = & nvidia-smi --query-compute-apps=process_name,used_memory --format=csv,noheader,nounits 2>$null
    foreach ($g in $gpuOut) {
        $g = ($g + "").Trim()
        if (-not $g) { continue }
        $parts = $g -split ","
        if ($parts.Count -ge 2) {
            $pname = [System.IO.Path]::GetFileNameWithoutExtension($parts[0].Trim())
            if ($pname -match "^kyty_emulator") { continue }
            $vram = $parts[1].Trim()
            $lines += "$ts,gpu_compute,$pname,0,0,$vram"
        }
    }

    if ($lines.Count -gt 0) {
        Add-Content -Path $Out -Value $lines -Encoding ascii
    }

    $prev = $curr
    $prevTime = $now
}
