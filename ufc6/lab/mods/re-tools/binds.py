# Every 0x5BFCE00(mgr, index, handler) binding: which manager (by the nearest preceding schema-name lea), index, handler.
import sys, re, struct, json, os
sys.path[:0] = [r'<home>\Documents\UFC6-Cheats-source', os.path.dirname(os.path.abspath(__file__))]
import eb
D = eb.load(r'<game>\eboot.bin'); v, s, o = eb.SEGS[0]; seg = D[o:o + s]
S = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'schema.json')))
def fstart(va):
    i = eb.va2off(va); return eb.off2va(D.rfind(b'\x55\x48\x89\xe5', 0, i))
out = {}
for m in re.finditer(rb'[\xe8\xe9]', seg):
    i = m.start(); t = v + i + 5 + struct.unpack_from('<i', seg, i + 1)[0]
    if t != 0x5BFCE00: continue
    w = seg[i - 30:i]
    me = re.search(rb'\xbe(.{4})', w, re.S); md = list(re.finditer(rb'\x48\x8d\x15(.{4})', w, re.S))
    if not me or not md: continue
    idx = struct.unpack('<I', me.group(1))[0]; j = i - 30 + md[-1].start()
    h = v + j + 7 + struct.unpack_from('<i', seg, j + 3)[0]
    out.setdefault(fstart(v + i), []).append((idx, h))
for f, lst in sorted(out.items()):
    # guess manager: the schema whose method names cover these indexes
    idxs = {i for i, _ in lst}
    cands = [k for k, cols in S.items() if all(str(i) in cols for i in idxs) and all(cols[str(i)] and cols[str(i)][0].isupper() for i in idxs)]
    best = None
    for k in cands:
        cols = S[k]; mx = max(int(x) for x in cols)
        if min(idxs) > mx - len(idxs) - 30: best = k if best is None else best + '|' + k
    print('reg %X  (%s)' % (f, best))
    for i, h in lst:
        nm = '/'.join(sorted({S[k].get(str(i), '?') for k in (best or '').split('|') if k}))
        print('   %3d %-32s -> %X' % (i, nm, h))
