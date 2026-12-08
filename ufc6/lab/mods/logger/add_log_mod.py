# Adds the "Career log" mod (career-log-mod.json) to a launcher's cheat file, the way
# make_pro_patch.py adds the DLSS patches. Off unless --on. Stdlib only, no game files read.
# Usage: python -I add_log_mod.py <in.json> <out.json> [--on]
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def add(patch, mod, on):
    patch['mods'] = [m for m in patch['mods'] if m.get('name') != mod['name']]
    patch['mods'].append(dict(mod, enabled=on))
    return patch


def main():
    src, dst = sys.argv[1], sys.argv[2]
    on = '--on' in sys.argv[3:]
    mod = json.load(open(os.path.join(HERE, 'career-log-mod.json')))
    patch = add(json.load(open(src)), mod, on)
    with open(dst, 'w') as f:
        json.dump(patch, f, indent=1)
    print('career log %s (%d hooks) -> %s' % ('ON' if on else 'off', len(mod['log']), dst))


if __name__ == '__main__':
    if sys.argv[1:] == ['--test']:
        p = add({'mods': [{'name': 'x'}]}, {'name': 'L', 'log': [1]}, True)
        p = add(p, {'name': 'L', 'log': [1]}, False)
        assert [m['name'] for m in p['mods']] == ['x', 'L'] and p['mods'][1]['enabled'] is False
        print('ok')
    else:
        main()
