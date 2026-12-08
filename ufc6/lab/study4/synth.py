# synth.py <out dir> <N>: two "captures" of 0df40019's b0 (600 words) for KYTY_CB_BENCH: words 0..67
# (per-frame matrices) differ between them, the PCF tap table (68..547) and the kernel configs
# (548..555: count N, start 0, row stride N, 0; for both selector values) agree.
import random, struct, sys
out, n = sys.argv[1], int(sys.argv[2])
rng = random.Random(1)
common = [struct.unpack('<I', struct.pack('<f', rng.uniform(-2, 2)))[0] for _ in range(600)]
for k in range(2):
    words = list(common)
    for w in range(68):
        words[w] = struct.unpack('<I', struct.pack('<f', rng.uniform(-100, 100)))[0]
    for sel in range(2):
        words[548 + 4 * sel: 552 + 4 * sel] = [n, 0, n, 0]
    with open(f'{out}/cb_0df40019f205c72d_{k}_b0.bin', 'wb') as f:
        f.write(struct.pack(f'<{len(words)}I', *words))
