#!/bin/sh
# bench.sh <out-name> [bench args...]: study build's shader bench from run\ (game switches set; other
# env such as KYTY_CB_SPECIALIZE / KYTY_CB_BENCH passes through) -> lab/study4/<out-name>.txt.
cd <repo>/run || exit 1
name=$1; shift
KYTY_UNIFORM_BUFFERS=1 KYTY_WAVE64_PROJECTION=1 KYTY_HALF_UNIFORM=1 \
  <repo>-study/build/kyty_emulator.exe --shader-bench _PipelineCache/PPSA23566.shaders "$@" \
  > <repo>/lab/study4/$name.txt 2>&1
