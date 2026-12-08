# Build a map of RELATIVE relocations (target VA -> value) from eboot.bin, cached as rel.pkl
import sys, struct, pickle, os, re
sys.path.insert(0, r'<home>\Documents\UFC6-Cheats-source'); import eb
P = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'rel.pkl')
def load():
    if os.path.exists(P): return pickle.load(open(P, 'rb'))
    D = eb.D or eb.load(r'<game>\eboot.bin')
    # find the RELA table: a run of 24-byte entries with r_info == 8 (R_X86_64_RELATIVE)
    m = {}
    for x in re.finditer(rb'\x08\x00\x00\x00\x00\x00\x00\x00', D):
        i = x.start() - 8
        if i % 8: continue
        off, info, add = struct.unpack_from('<QQq', D, i)
        if info == 8 and 0x7eec000 <= off < 0x10000000 and 0 <= add < 0x10000000: m[off] = add
    pickle.dump(m, open(P, 'wb')); return m
if __name__ == '__main__':
    eb.load(r'<game>\eboot.bin'); R = load(); print(len(R))
    base = int(sys.argv[1], 16); n = int(sys.argv[2]) if len(sys.argv) > 2 else 16
    for i in range(n):
        a = base + 8 * i; v = R.get(a)
        raw = struct.unpack('<Q', eb.rd(a, 8))[0]
        print('%X: %s raw=%X %s' % (a, ('%X' % v) if v is not None else '-', raw, (eb.cstr(v, 60) or '') if v else ''))
