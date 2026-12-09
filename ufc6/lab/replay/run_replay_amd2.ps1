# AMD iGPU (Vulkan device 1) copy of run_replay.ps1: own exe copy, own run folder (keeps run\_PipelineCache safe).
param(
    [string]$CaptureDir = "<repo>\run\_captures\20261207_154047",
    [int]$Frames = 0,
    [int]$Warmup = 30,
    [string]$Tag = "baseline",
    [hashtable]$ExtraEnv = @{},
    [string]$RunDir = "<repo>\lab\replay\run-amd2",
    [string]$Async = "true",
    [string]$Precompile = "true"
)

$ErrorActionPreference = 'Stop'

# Hard guard: never run while the live game is open.
if (Get-Process kyty_emulator*,kyty_replay_amd2 -ErrorAction SilentlyContinue) {
    Write-Error "GAME-RUNNING: close kyty_emulator before running headless replay."
    exit 1
}

$root = "<repo>"
$runDir = if ($RunDir) { $RunDir } else { Join-Path $root "run" }
$replayExe = Join-Path $root "lab\replay\kyty_replay_amd2.exe"
$srcExe = if ($env:KYTY_REPLAY_SRC_EXE) { $env:KYTY_REPLAY_SRC_EXE } else { Join-Path $root "run\kyty_emulator-merge.exe" }

Copy-Item $srcExe $replayExe -Force
if (Test-Path (Join-Path $runDir "kyty_emulator-merge.pdb")) {
    Copy-Item (Join-Path $runDir "kyty_emulator-merge.pdb") (Join-Path $root "lab\replay\kyty_replay_amd2.pdb") -Force
}

$stamp = Get-Date -Format "yyyyMMdd_HHmmss"
$logPath = Join-Path $root "lab\replay\_logs\${stamp}_replay_amd2_${Tag}.log"
New-Item -ItemType Directory -Force -Path (Split-Path $logPath) | Out-Null

# Exact Play-perf fight environment (pro native1440 dlaa crowd fullshadows rt01 nozones replace tctrust) + offscreen window.
$envMap = @{
    "KYTY_WINDOW_OFFSCREEN"        = "1"
    "KYTY_DEBUG_UNBUFFERED"        = "1"
    "KYTY_TRINITY_MODE"            = "1"
    "KYTY_DLSS_DIR"                = "<home>\Desktop\PORTHEON-5.1.1\games\UFC6\novo\dlss"
    "KYTY_SHADER_REPLACE"          = (Join-Path $root "lab\study5\replace")
    "KYTY_UNIFORM_BUFFERS"         = "1"
    "KYTY_WAVE64_PROJECTION"       = "1"
    "KYTY_HALF_UNIFORM"            = "1"
    "KYTY_GLOBAL_BARRIER_LITE"     = "1"
    "KYTY_COMPUTE_CHAIN"           = "1"
    "KYTY_CHAIN_IMAGE_SKIP"        = "1"
    "KYTY_SAMPLE_GENERAL"          = "1"
    "KYTY_INDIRECT_IN_CHAIN"       = "1"
    "KYTY_LATER_ACCESS"            = "1"
    "KYTY_GPU_WRITE_RANGES"        = "1"
    "KYTY_DEFER_DIRTY_READS"       = "1"
    "KYTY_GPU_DIRTY_TRACK"         = "1"
    "KYTY_LABEL_JOIN_UPLOADS"      = "1"
    "KYTY_INDIRECT_THREADS_GPU"    = "1"
    "KYTY_WRITE_DATA_BACKED"       = "1"
    "KYTY_VB_IB_CACHE"             = "1"
    "KYTY_DYNAMIC_STATE_CHAIN"     = "1"
    "KYTY_WRITE_DATA_SPLIT"        = "1"
    "KYTY_FILL_BATCH"              = "1"
    "KYTY_THREADCOUNT_MERGE"       = "1"
    "KYTY_THREADCOUNT_CPU"         = "1"
    "KYTY_UPSCALER_BARRIER_NARROW" = "1"
    "KYTY_UPLOAD_BATCH_NARROW"     = "1"
    "KYTY_FILL_BATCH_NARROW"       = "1"
    "KYTY_TILER_BARRIER_NARROW"    = "1"
    "KYTY_SHADER_BARRIER_NARROW"   = "1"
    "KYTY_THREADCOUNT_BATCH"       = "1"
    "KYTY_THREADCOUNT_TRUST_UNTRACKED" = "1"
    "KYTY_BDA_ZERO_PAGE"           = "0"
    "KYTY_PRESENT_WHEN_READY"      = "1"
}
foreach ($k in $ExtraEnv.Keys) {
    $envMap[$k] = $ExtraEnv[$k]
}

$prevEnv = @{}
foreach ($k in $envMap.Keys) {
    $prevEnv[$k] = [System.Environment]::GetEnvironmentVariable($k, "Process")
    [System.Environment]::SetEnvironmentVariable($k, $envMap[$k], "Process")
}

$argList = @(
    "--gpu", "1",
    "--shader-precompile", $Precompile,
    "--game", "<game>",
    "--frame-replay", $CaptureDir,
    "--frame-replay-frames", "$Frames",
    "--frame-replay-warmup", "$Warmup",
    "--screen-width", "2560",
    "--screen-height", "1440",
    "--present-mode", "Mailbox",
    "--no-splash",
    "--perf-overlay", "false",
    "--gpu-timestamp-scale", "100",
    "--gpu-frames-ahead", "1",
    "--async-pipelines", $Async,
    "--trophy-notifications", "false",
    "--vblank-frequency", "120",
    "--drain-stats", $(if ($env:KYTY_REPLAY_DRAIN_SEC) { $env:KYTY_REPLAY_DRAIN_SEC } else { "30" })
)

Push-Location $runDir
try {
    Write-Output "Running replay -> $logPath"
    & $replayExe @argList *> $logPath
    $code = $LASTEXITCODE
} finally {
    Pop-Location
    foreach ($k in $prevEnv.Keys) {
        [System.Environment]::SetEnvironmentVariable($k, $prevEnv[$k], "Process")
    }
}

Write-Output "EXIT_CODE=$code"
Get-Content $logPath | Select-String -Pattern "frame-replay:|drain-stats:|error|fatal|exception|Last words|portability:|Compute pipelines:" | Select-Object -Last 30
exit $code
