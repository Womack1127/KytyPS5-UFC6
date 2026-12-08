# cmpset.py base.txt new.txt: the journal grows between runs (record numbers shift), so compare per
# guest shader: every spirv hash base produced must also be produced by new.
import re, sys
from collections import defaultdict
pat = re.compile(r'^(\S+)\s+([0-9a-f]{16})\s+(\w+)\s.*?\s([0-9a-f]{16})\s+\S+\s.*?(val=\S+|$)')
def load(path):
    rows = defaultdict(set); vals = defaultdict(int)
    for line in open(path, encoding='utf-8', errors='replace'):
        m = pat.match(line)
        if m: rows[m.group(2)].add(m.group(4)); vals[m.group(5) or 'none'] += 1
    return rows, vals
(a, _), (b, vb) = load(sys.argv[1]), load(sys.argv[2])
missing = [(h, s) for h in a for s in a[h] if s not in b.get(h, set())]
print(f'base shaders {len(a)} new shaders {len(b)}; base spirv hashes not reproduced: {len(missing)}')
for h, s in missing[:20]: print('  ', h, s)
print('validation', dict(vb))
