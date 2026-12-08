# cmphash.py base.txt new.txt: records whose spirv_xxh3 differ, and validation results of new.txt.
import re, sys
pat = re.compile(r'^(\S+)\s+([0-9a-f]{16})\s+(\w+)\s.*?\s([0-9a-f]{16})\s+\S+\s.*?(val=\S+|$)')
def load(path):
    rows = {}
    for line in open(path, encoding='utf-8', errors='replace'):
        m = pat.match(line)
        if m: rows[m.group(1)] = (m.group(2), m.group(3), m.group(4), m.group(5))
    return rows
a, b = load(sys.argv[1]), load(sys.argv[2])
diff = [k for k in a if k in b and a[k][2] != b[k][2]]
print(f'base {len(a)} new {len(b)} common {len(set(a) & set(b))} differ {len(diff)}')
for k in diff[:20]: print(' ', k, a[k][0], a[k][1], a[k][2], '->', b[k][2])
vals = {}
for v in b.values(): vals[v[3] or 'none'] = vals.get(v[3] or 'none', 0) + 1
print('validation', vals)
