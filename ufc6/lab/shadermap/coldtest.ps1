# First-launch (cold) replay tests for the shader map: each case in its own empty run folder.
param([int]$Frames = 200, [string]$Exe = "kyty_emulator-c27b.exe", [string[]]$Only = @())
$root = "<repo>"
$env:KYTY_REPLAY_SRC_EXE = Join-Path $root "lab\gemini-return\cloud-27\$Exe"
$map  = Join-Path $root "lab\shadermap\shader_map.json"
$cap  = Join-Path $root "run\_captures\20261207_203548"
$game = "<game>"
$base = Join-Path $root "lab\shadermap\cold"
$out  = Join-Path $root "lab\shadermap\coldtest.txt"
$cases = @(
    @{ Tag = "B_map_async";    Dir = "B"; Async = "true";  Env = @{ KYTY_SHADER_MAP = $map; KYTY_SHADER_MAP_ROOT = $game } },
    @{ Tag = "C_map_noasync";  Dir = "C"; Async = "false"; Env = @{ KYTY_SHADER_MAP = $map; KYTY_SHADER_MAP_ROOT = $game } },
    @{ Tag = "D_B_second_run"; Dir = "B"; Async = "true";  Env = @{ KYTY_SHADER_MAP = $map; KYTY_SHADER_MAP_ROOT = $game } }
)
if (Test-Path $base) { Remove-Item $base -Recurse -Force }
if ($Only) { $cases = @($cases | Where-Object { $Only -contains $_.Tag }) }
foreach ($c in $cases) {
    if (Get-Process kyty_emulator* -ErrorAction SilentlyContinue) { "GAME-RUNNING: stopped" | Tee-Object $out -Append; exit 1 }
    $dir = Join-Path $base $c.Dir
    New-Item -ItemType Directory -Force $dir | Out-Null
    $tag = "cold_" + $c.Tag
    $job = Start-Job -ScriptBlock { param($r, $cp, $t, $f, $e, $d, $a)
        & (Join-Path $r "lab\replay\run_replay.ps1") -CaptureDir $cp -Tag $t -Frames $f -ExtraEnv $e -RunDir $d -Async $a
    } -ArgumentList $root, $cap, $tag, $Frames, $c.Env, $dir, $c.Async
    if (-not (Wait-Job $job -Timeout 420)) {
        Get-Process kyty_replay_bench -ErrorAction SilentlyContinue | Stop-Process -Force
        "$tag TIMEOUT" | Tee-Object $out -Append
    }
    Receive-Job $job -ErrorAction SilentlyContinue | Out-Null
    $log = Get-ChildItem (Join-Path $root "lab\replay\_logs") -Filter "*_replay_$tag.log" | Sort-Object LastWriteTime | Select-Object -Last 1
    $lines = Get-Content $log.FullName
    $skips = @($lines | Where-Object { $_ -match "^async-skip" })
    $trans = @($skips | Where-Object { $_ -match "translating" }).Count
    "== $tag  async-skips=$($skips.Count) (translating=$trans, pipeline=$($skips.Count - $trans))" | Tee-Object $out -Append
    $lines | Where-Object { $_ -match "portability: vendor|Shader map:|Shader precompile:|frame-replay: done|replacements=|Fatal|Last words" } |
        ForEach-Object { "   " + $_.Substring(0, [Math]::Min(230, $_.Length)) } | Tee-Object $out -Append
}
"COLDTEST-DONE" | Tee-Object $out -Append
