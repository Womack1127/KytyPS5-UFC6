"""Check shader_map.json carries no guest shader code: no 16-byte run of any journal code blob
appears anywhere in a record's meta_b64, and no other field is long enough to hold code.
Usage: python -I check_codefree.py <journal.shaders> <shader_map.json>"""
import base64, json, sys
sys.path.insert(0, r'<repo>\tools\shader-map')
from build_map import parse_journal

_, blobs, _ = parse_journal(sys.argv[1])
W = 16
windows = set()
for data in blobs.values():
    for i in range(0, len(data) - W + 1, 4):
        w = data[i:i + W]
        if w.count(0) < 12:          # skip near-zero padding runs, which match any zero-filled metadata
            windows.add(w)
m = json.load(open(sys.argv[2]))
hits = 0
for r in m['records']:
    meta = base64.b64decode(r['meta_b64'])
    for i in range(len(meta) - W + 1):
        if meta[i:i + W] in windows:
            hits += 1
            break
longest = max(len(str(v)) for r in m['records'] for k, v in r.items() if k != 'meta_b64')
print(f"blobs={len(blobs)} code windows={len(windows)} records={len(m['records'])} "
      f"records with code in meta={hits} longest other field={longest} chars")
print("CODE-FREE" if hits == 0 else "CONTAINS CODE")
