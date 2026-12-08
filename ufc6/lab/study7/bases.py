# bases.py <log> <out.txt>: per dumped dispatch of cs 11699e14, the 23 buffer bases and sizes from the
# KYTY_DEBUG_DISPATCH_INPUTS print ("<index> <base0> <size0> ... <base22> <size22>", hex).
import re, sys
out, cur, bufs = [], None, {}
for line in open(sys.argv[1], encoding='utf-8', errors='replace'):
    m = re.match(r'dispatch-inputs: cs 11699e14b6c65766 #(\d+) ', line)
    if m:
        if cur is not None and len(bufs) == 23: out.append((cur, bufs))
        cur, bufs = int(m[1]), {}
        continue
    m = re.match(r'\s+buffer (\d+) first_use_pc=\S+ scalar=\d written=\d base=0x([0-9a-f]+) size=0x([0-9a-f]+)', line)
    if m and cur is not None: bufs[int(m[1])] = (m[2], m[3])
if cur is not None and len(bufs) == 23: out.append((cur, bufs))
with open(sys.argv[2], 'w') as f:
    for i, b in out: f.write(f'{i} ' + ' '.join(f'{b[k][0]} {b[k][1]}' for k in range(23)) + '\n')
print(len(out), 'dispatches')
