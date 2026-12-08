#!/bin/sh
# Byte-identity and replacement checks for study5; stops if the game starts.
g() { while tasklist | grep -qi kyty_emulator; do sleep 60; done; }  # wait while the game (kyty_emulator-merge.exe) or any kyty_emulator* bench runs
L=<repo>/lab/study5; B=<repo>-study2/build
SNAP=<home>/AppData/Local/Temp/claude/s/944302697314/scratchpad/PPSA23566.shaders
export KYTY_UNIFORM_BUFFERS=1 KYTY_WAVE64_PROJECTION=1 KYTY_HALF_UNIFORM=1
[ -f $SNAP ] || cp <repo>/run/_PipelineCache/PPSA23566.shaders $SNAP || exit 1
g build; [ -n "$SKIP_BUILD" ] || cmd //c "<repo>\lab\study5\build-study2-ff.cmd" > $L/build_hook.log 2>&1 || { echo BUILD-FAILED; exit 1; }
cd <repo>/run || exit 1
g nohook; $B/kyty_emulator_nohook.exe --shader-bench $SNAP --validate > $L/bench_nohook.txt 2>&1; echo nohook=$?
g hook;   $B/kyty_emulator.exe --shader-bench $SNAP --validate > $L/bench_base.txt 2>&1; echo hook=$?
g repl;   KYTY_SHADER_REPLACE='<repo>\lab\study5\replace' $B/kyty_emulator.exe --shader-bench $SNAP --hash 0df40019 --validate --time > $L/bench_replace.txt 2>&1; echo repl=$?
g scal;   KYTY_UNIFORM_SCALARS=1 $B/kyty_emulator.exe --shader-bench $SNAP --hash 0df40019 --validate --time --out '<repo>\lab\study5\dump_scalars' > $L/bench_scalars.txt 2>&1; echo scal=$?
echo ALL-DONE
