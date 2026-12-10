param(
    [string]$Tag,
    [string]$Exe = "<repo>\lab\gemini-return\cloud-28\run-c28\kyty_emulator-c29b.exe",
    [string]$Replace = "<repo>\lab\study5\replace",
    [string]$Extra = "",          # "K=V;K=V"
    [int]$Frames = 200
)
# Fight replay driver for PGO training/checks: v1.1 switches + optional extras, isolated run-c28 folder, guarded.
if (Get-Process kyty_emulator* -ErrorAction SilentlyContinue) { Write-Output "GAME-RUNNING"; exit 1 }
$env:KYTY_REPLAY_SRC_EXE = $Exe
$envs = @{
    "KYTY_SHADER_REPLACE" = $Replace
    "KYTY_CROSS_BUFFER_CACHE" = "1"; "KYTY_VB_IB_CACHE" = "1"; "KYTY_REFRESH_FAST" = "1"
    "KYTY_SAMPLER_GROUP" = "1"; "KYTY_STAGE_RECORD_FAST" = "1"; "KYTY_THREADCOUNT_BATCH_TRUST_CHAIN" = "1"
}
foreach ($kv in ($Extra -split ';')) { if ($kv -match '^([^=]+)=(.*)$') { $envs[$Matches[1]] = $Matches[2] } }
& <repo>\lab\replay\run_replay.ps1 -CaptureDir <repo>\run\_captures\20261207_203548 `
    -RunDir <repo>\lab\gemini-return\cloud-28\run-c28 -Frames $Frames -Warmup 30 -Tag $Tag -ExtraEnv $envs
