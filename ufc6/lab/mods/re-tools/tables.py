import sys, re, struct, collections
sys.path.insert(0, r'<home>\Documents\UFC6-Cheats-source')
import eb
D = eb.load(r'<game>\eboot.bin'); v, s, o = eb.SEGS[0]
targets = {int(a, 16) for a in sys.argv[1:]}
seg = D[o:o + s]; names = collections.Counter(); users = collections.defaultdict(set)
for m in re.finditer(rb'\xe8', seg):
    i = m.start(); t = v + i + 5 + struct.unpack_from('<i', seg, i + 1)[0]
    if t not in targets: continue
    for back in range(7, 40):
        j = i - back
        if seg[j:j + 3] == b'\x48\x8d\x35':
            sva = v + j + 7 + struct.unpack_from('<i', seg, j + 3)[0]; n = eb.cstr(sva, 80)
            if n: names[n] += 1; users[n].add(v + i)
            break
for n, c in sorted(names.items()): print('%-40s %3d  e.g. %X' % (n, c, min(users[n])))
