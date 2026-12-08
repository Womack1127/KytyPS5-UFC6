import re, sys
# usage: python -I cmp_xxh3.py base.txt new.txt  -> compares the spirv_xxh3 column per (rec, hash)
row = re.compile(r'^(\d+)\s+([0-9a-f]{16})\s+\S+\s+\d+\s+\S+(?:\s+\S+){7}\s+([0-9a-f]{16}|-+)\s')
def load(p):
    d = {}
    for l in open(p, encoding='utf-8', errors='replace'):
        m = row.match(l)
        if m: d[(m[1], m[2])] = m[3]
    return d
a, b = load(sys.argv[1]), load(sys.argv[2])
diff = [k for k in a if a[k] != b.get(k)]
print(f'base {len(a)} rows, new {len(b)} rows, differing or missing {len(diff)}, extra {len(set(b) - set(a))}')
for k in diff[:20]: print(k, a[k], b.get(k))
sys.exit(1 if diff or set(b) - set(a) else 0)
