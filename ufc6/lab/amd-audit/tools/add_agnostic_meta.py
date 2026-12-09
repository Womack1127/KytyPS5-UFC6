import shutil, sys
from pathlib import Path
# add_agnostic_meta.py SRC OUT prefix,... : OUT = copy of SRC + wave-agnostic .meta for each prefix's _iface_ .spv
src, out, prefixes = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3].split(',')
assert not out.exists(), 'OUT exists'
shutil.copytree(src, out)
for p in prefixes:
    spvs = list(out.glob(p + '_iface_*.spv'))
    assert len(spvs) == 1, (p, spvs)
    meta = spvs[0].with_suffix('.meta')
    assert not meta.exists(), meta
    meta.write_text('# wave-size agnostic (no subgroup ops, or quad ops only): any host subgroup size\n'
                    'min_subgroup=1\nmax_subgroup=128\n', newline='\n')
    print('meta', meta.name)
