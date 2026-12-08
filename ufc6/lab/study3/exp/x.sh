#!/bin/sh
# x.sh <name> <transform.py or -> <hash-prefix>: transform the study3 dump, assemble, driver regs/size.
if tasklist | grep -qi kyty_emulator-merge; then echo GAME-RUNNING; exit 1; fi
L=<repo>/lab; S=$L/study3
H=$3
SRC=$(ls $S/dump_base/spv_${H}*.spvasm | head -1)
OUT=$S/exp/$1_$H
if [ "$2" = "-" ]; then cp "$SRC" $OUT.spvasm; else python -I $2 "$SRC" $OUT.spvasm || exit 1; fi
$L/spvtools/spirv-as.exe --target-env vulkan1.3 $OUT.spvasm -o $OUT.spv || exit 1
$L/spvtools/spirv-val.exe --target-env vulkan1.3 $OUT.spv || echo VAL-FAIL
(cd <repo>/run && KYTY_BENCH_SPV_FILE=$OUT.spv KYTY_UNIFORM_BUFFERS=1 KYTY_WAVE64_PROJECTION=1 KYTY_HALF_UNIFORM=1 $L/bench-spvswap.exe --shader-bench _PipelineCache/PPSA23566.shaders --hash $H --time 2>&1 | grep -o "Register Count=[0-9]*\|Binary Size=[0-9]*\|failed.*" | tr '\n' ' '); echo " <- $1 $H"
