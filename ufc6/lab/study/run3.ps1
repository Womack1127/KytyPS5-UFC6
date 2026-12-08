param([string]$Name,[string]$Transform='-',[string]$Hash='0df40019',[string]$Base)
$L='<repo>\lab'; $S="$L\study"
if(-not $Base){ $Base=(gci "$S\base_cur\spv_${Hash}*.spvasm" | select -First 1).FullName }
$out="$S\exp\${Name}_$Hash"
if($Transform -eq '-'){ Copy-Item $Base "$out.spvasm" -Force } else { python -I $Transform $Base "$out.spvasm"; if($LASTEXITCODE){exit 1} }
& "$L\spvtools\spirv-as.exe" --target-env vulkan1.3 "$out.spvasm" -o "$out.spv"; if($LASTEXITCODE){exit 1}
cd <repo>\run
$env:KYTY_UNIFORM_BUFFERS='1';$env:KYTY_WAVE64_PROJECTION='1';$env:KYTY_HALF_UNIFORM='1';$env:KYTY_BENCH_SPV_FILE="$out.spv"
$r = & "$L\bench-spvswap.exe" --shader-bench _PipelineCache/PPSA23566.shaders --hash $Hash --time 2>&1 | Out-String
$m=[regex]::Match($r,'Register Count=(\d+) Binary Size=(\d+)'); $f=[regex]::Match($r,'failed.*')
"$Name $Hash regs=$($m.Groups[1].Value) size=$($m.Groups[2].Value) $($f.Value)"
