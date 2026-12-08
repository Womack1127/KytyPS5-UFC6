#!/bin/sh
# Waits for the game to close (guarded.sh), then benches 0df40019 plain and with baked synthetic b0.
cd <repo>/lab/study4; S=<repo>/lab/study4/synth
run() { name=$1; shift; ./guarded.sh $name.log ./bench.sh $name --hash 0df40019 --time --validate "$@" >/dev/null; echo "$name: $(grep -o 'Register Count=[0-9]*\|Binary Size=[0-9]*' $name.txt | tr '\n' ' ') $(grep -o 'val=[a-zA-Z]*' $name.txt | head -1)"; }
run h_plain --out $S/dump_plain
for n in 2 4 8; do KYTY_CB_SPECIALIZE=0df40019 KYTY_CB_BENCH=$S/n$n/cb_0df40019f205c72d_0_b0.bin,$S/n$n/cb_0df40019f205c72d_1_b0.bin run h_n$n --out $S/dump_n$n; done
KYTY_CB_SPECIALIZE=0df40019 KYTY_CB_BENCH=$S/n4/cb_0df40019f205c72d_0_b0.bin run h_n4all
