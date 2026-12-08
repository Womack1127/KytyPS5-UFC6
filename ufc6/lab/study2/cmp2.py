import re, sys
# usage: cmp2.py base.txt new.txt  (bench outputs; UTF-16 or UTF-8)
def load(p):
    raw = open(p, 'rb').read()
    text = raw.decode('utf-16') if raw[:2] in (b'\xff\xfe', b'\xfe\xff') else raw.decode('utf-8', 'replace')
    d = {}; st = None
    for l in text.splitlines():
        m = re.search(r'Register Count=(\d+) Binary Size=(\d+)', l)
        if m: st = (int(m.group(1)), int(m.group(2))); continue
        m = re.match(r'^(\d+)\s+([0-9a-f]{16}) (\w\w)\s+\S+\s+\S+\s+\S+\s+\S+\s+(\d+)\s+(\d+)\s+\d+\s+\d+\s+(\d+)\s+([0-9a-f]{16})', l)
        if m:
            val = re.search(r'val=(\w+)', l)
            d[(m.group(1), m.group(2))] = dict(hash=m.group(2), st=m.group(3), insts=int(m.group(4)), sel=int(m.group(6)),
                                               spv=m.group(7), stats=st, val=val.group(1) if val else None)
            st = None
    return d
def occ(r): return min(48, 65536 // (((r + 7) // 8) * 8 * 32))
a, b = load(sys.argv[1]), load(sys.argv[2])
common = [k for k in a if k in b]
changed = [k for k in common if a[k]['spv'] != b[k]['spv']]
print(f'records {len(a)}/{len(b)} common {len(common)} spirv changed {len(changed)}')
print('val (new):', {v: sum(1 for k in b if b[k]['val'] == v) for v in set(x['val'] for x in b.values())})
timed = [k for k in changed if a[k]['stats'] and b[k]['stats']]
if timed:
    tb = sum(a[k]['stats'][1] for k in timed); ta = sum(b[k]['stats'][1] for k in timed)
    print(f'timed changed {len(timed)}: code {tb}->{ta} ({(ta-tb)*100/tb:+.2f}%) regs fewer',
          sum(b[k]['stats'][0] < a[k]['stats'][0] for k in timed), 'more', sum(b[k]['stats'][0] > a[k]['stats'][0] for k in timed),
          'occ up', sum(occ(b[k]['stats'][0]) > occ(a[k]['stats'][0]) for k in timed),
          'down', sum(occ(b[k]['stats'][0]) < occ(a[k]['stats'][0]) for k in timed))
for k in sorted(changed, key=lambda k: -(a[k]['stats'] or (0, 0))[1]):
    x, y = a[k], b[k]
    print(f"{k[0]:>5} {x['hash']} {x['st']} insts {x['insts']}->{y['insts']} sel {x['sel']}->{y['sel']}",
          f"regs {x['stats'][0]}->{y['stats'][0]} bin {x['stats'][1]}->{y['stats'][1]}" if x['stats'] and y['stats'] else '',
          f"val {y['val']}")
