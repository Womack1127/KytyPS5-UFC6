# v1.3 PGO pipeline with the v1.3 toolchain (LLVM 23). Waits while the game runs. Output: lab\pgo\pgo23.txt
$S='<home>\AppData\Local\Temp\claude\s\020648121080\scratchpad'; $K='<repo>'; $P="$K\lab\pgo"
$G="$K\lab\gemini-return"; $run="$G\cloud-28\run-c28"; $rep="$G\cloud-29a\replace-c29a-keep"; $out="$P\pgo23.txt"
function Log($m) { "$(Get-Date -f HH:mm:ss) $m" | Add-Content $out }
function WaitGame { while (Get-CimInstance Win32_Process -Filter "Name LIKE 'kyty%' AND NOT CommandLine LIKE '%frame-replay%'") { Start-Sleep 60 } }
function Build($mode) {
  WaitGame; Log "build $mode start"
  $proc = Start-Process cmd -ArgumentList '/c',"$P\build_pgo23.cmd $mode > $P\build23_$mode.log 2>&1" -PassThru -NoNewWindow
  Start-Sleep 2; try { $proc.PriorityClass = 'BelowNormal' } catch {}
  $proc.WaitForExit(); Log "build $mode exit $($proc.ExitCode)"
  Select-String "$P\build23_$mode.log" -Pattern ' error|FAILED|Shader cache key' | select -First 10 | % { '   ' + $_.Line.Substring(0,[Math]::Min(200,$_.Line.Length)) } | Add-Content $out
  return $proc.ExitCode
}
function Replay($tag, $exe, $frames, $extra) {
  WaitGame
  $r = pwsh -NoProfile -File "$S\c29_replay.ps1" -Tag $tag -Frames $frames -Exe $exe -Replace $rep -Extra $extra
  Log "$tag $(($r | Select-String 'EXIT_CODE') -join '') $(($r | Select-String 'avg=.*' | % { $_.Matches[0].Value }) -join '') $(($r | Select-String 'mismatch=\d+' | % { $_.Matches[0].Value } | select -Last 1))"
}
"start $(Get-Date -f HH:mm:ss)" | Set-Content $out
WaitGame; Log "plain build start"
$proc = Start-Process cmd -ArgumentList '/c',"$K\build-v13.cmd > $P\build23_plain.log 2>&1" -PassThru -NoNewWindow
Start-Sleep 2; try { $proc.PriorityClass = 'BelowNormal' } catch {}; $proc.WaitForExit(); Log "plain build exit $($proc.ExitCode)"
if ($proc.ExitCode -ne 0) { Log 'FAILED plain'; exit 1 }
Copy-Item "$K\build-v13\kyty_emulator.exe" "$run\kyty_emulator-v13c44.exe" -Force
if ((Build gen) -ne 0) { Log 'FAILED gen'; exit 1 }
$raw="$P\raw23"; New-Item -ItemType Directory -Force $raw | Out-Null; Remove-Item "$raw\*.profraw" -ErrorAction SilentlyContinue
$opt3='KYTY_CROSS_BUFFER_CACHE=1;KYTY_VB_IB_CACHE_V2=1;KYTY_STATS_THROTTLE=1;KYTY_DEPTH_STENCIL_REUSE=1;KYTY_SAMPLE_DEPTH_CLEAN=1;KYTY_DEPTH_EPOCH_EXACT=1;KYTY_TRANSIT_INLINE=1'
Replay train_opt3 "$K\build-pgo23-gen\kyty_emulator.exe" 220 "LLVM_PROFILE_FILE=$raw\kyty-%p.profraw;$opt3"
Replay train_plain "$K\build-pgo23-gen\kyty_emulator.exe" 220 "LLVM_PROFILE_FILE=$raw\kyty-%p.profraw"
$files = @(Get-ChildItem "$raw\*.profraw" | ? Length -gt 0)
Log "profiles: $($files.Count)"; if ($files.Count -eq 0) { Log 'FAILED no profile'; exit 1 }
& "$K\llvm-23\bin\llvm-profdata.exe" merge -o "$P\kyty23.profdata" $files.FullName 2>&1 | Add-Content $out
if ($LASTEXITCODE -ne 0) { Log 'FAILED merge'; exit 1 }
if ((Build use) -ne 0) { Log 'FAILED use'; exit 1 }
Copy-Item "$K\build-pgo23-use\kyty_emulator.exe" "$run\kyty_emulator-v13c44pgo.exe" -Force
Log "exe $((Get-FileHash "$run\kyty_emulator-v13c44pgo.exe").Hash.Substring(0,12))"
Replay check_pgo "$run\kyty_emulator-v13c44pgo.exe" 220 'KYTY_DEBUG_DEVICE_FAULT_LITE=1'
Replay warm_plain "$run\kyty_emulator-v13c44.exe" 220 'KYTY_DEBUG_DEVICE_FAULT_LITE=1'   # first run of a new exe name is slow
for ($i=1; $i -le 4; $i++) {
  Replay "pair_plain_$i" "$run\kyty_emulator-v13c44.exe" 300 "KYTY_DEBUG_DEVICE_FAULT_LITE=1;$opt3"
  Replay "pair_pgo_$i" "$run\kyty_emulator-v13c44pgo.exe" 300 "KYTY_DEBUG_DEVICE_FAULT_LITE=1;$opt3"
}
Log 'done'
