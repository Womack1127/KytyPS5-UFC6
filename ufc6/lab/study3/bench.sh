#!/bin/sh
# bench.sh <out-name> [extra bench args...]; env (e.g. KYTY_UNIFORM_DYNAMIC) passes through.
# Aborts if the game runs, and kills its own bench as soon as the game starts (checked every 2 s).
# Output: lab/study2/<out-name>.txt (UTF-8).
if tasklist | grep -qi kyty_emulator-merge; then echo GAME-RUNNING; exit 1; fi
name=$1; shift
cd <repo>/run || exit 1
KYTY_UNIFORM_BUFFERS=1 KYTY_WAVE64_PROJECTION=1 KYTY_HALF_UNIFORM=1 \
  ${EXE:-<repo>-study/build/kyty_emulator.exe} --shader-bench _PipelineCache/PPSA23566.shaders "$@" \
  > <repo>/lab/study3/$name.txt 2>&1 &
pid=$!
winpid=$(cat /proc/$pid/winpid)
while kill -0 $pid 2>/dev/null; do
  if tasklist | grep -qi kyty_emulator-merge; then
    taskkill //F //PID $winpid >/dev/null 2>&1; kill $pid 2>/dev/null
    echo "$name ABORTED: game started"; exit 1
  fi
  sleep 2
done
wait $pid
echo "$name exit $?"
