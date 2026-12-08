# usage: run.sh <name> <python-transform-file or -> [hash]
SC=<repo>/lab
H=${3:-0df40019}
SRC=$(ls $SC/base2_$H/*.spvasm 2>/dev/null | head -1)
if [ -z "$SRC" ]; then mkdir -p $SC/base2_$H; (cd <repo>/run && KYTY_UNIFORM_BUFFERS=1 KYTY_WAVE64_PROJECTION=1 KYTY_HALF_UNIFORM=1 $SC/bench-spvswap.exe --shader-bench _PipelineCache/PPSA23566.shaders --hash $H --out $SC/base2_$H >/dev/null 2>&1); SRC=$(ls $SC/base2_$H/*.spvasm | head -1); fi
OUT=$SC/exp/$1_$H
if [ "$2" = "-" ]; then cp "$SRC" $OUT.spvasm; else python -I $2 "$SRC" $OUT.spvasm || exit 1; fi
$SC/spvtools/spirv-as.exe --target-env vulkan1.3 $OUT.spvasm -o $OUT.spv || exit 1
(cd <repo>/run && KYTY_BENCH_SPV_FILE=$OUT.spv KYTY_UNIFORM_BUFFERS=1 KYTY_WAVE64_PROJECTION=1 KYTY_HALF_UNIFORM=1 $SC/bench-spvswap.exe --shader-bench _PipelineCache/PPSA23566.shaders --hash $H --time 2>&1 | grep -o "Register Count=[0-9]*\|Binary Size=[0-9]*\|failed.*" | tr '\n' ' '); echo " <- $1 $H"
