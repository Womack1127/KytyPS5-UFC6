# Summarize one guest function from eboot.bin: strings it references, calls, DB column enums (esi before 0x56BD8E0).
# Usage: python -I fn.py <va hex> [maxbytes] [full]
import sys, re
sys.path.insert(0, r'<home>\Documents\UFC6-Cheats-source')
import eb, dis as D
eb.load(r'<game>\eboot.bin')
H = {k: v for k, v in __import__('json').load(open(r'<home>\Documents\UFC6-Cheats-source\handlers.json')).items()}
NAME = {v: k for k, v in H.items()}
KNOWN = {0x56BD8E0: 'col', 0x5A3D90: 'set_int', 0x4684010: 'set_str', 0x4676D20: 'set_bool', 0x56A3490: 'send',
         0x56A30B0: 'new_resp', 0x17C3CC0: 'free', 0x7EE86C0: 'stack_fail', 0x5C372C0: 'user_row', 0x17C5B50: 'get_key',
         0x56A3050: 'svc_alloc', 0x17C3CA0: 'alloc', 0x28EF850: 'bind'}
def lines(va, n):
    out = []
    for l in D.dis(va, n):
        out.append(l)
        if re.search(r': int +3$', l) and len(out) > 4: break
    return out
if __name__ == '__main__':
    va = int(sys.argv[1], 16); n = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x1800
    L = lines(va, n)
    if len(sys.argv) > 3: print('\n'.join(L)); sys.exit()
    last_esi = None; calls = {}
    print('%X %s  (%d instr)' % (va, NAME.get(va, ''), len(L)))
    for l in L:
        m = re.search(r'mov +esi,([0-9A-F]+)h?$', l)
        if m: last_esi = int(m.group(1), 16)
        m = re.search(r'call +([0-9A-F]+)$', l)
        if m:
            t = int(m.group(1), 16); tag = KNOWN.get(t, '')
            if t == 0x56BD8E0: print('   col 0x%X  @%s' % (last_esi if last_esi is not None else -1, l[:8]))
            calls[t] = calls.get(t, 0) + 1
        m = re.search(r'"(.+)"', l)
        if m: print('   str %-40s @%s' % (m.group(1)[:60], l[:8]))
        if re.search(r'call +qword ptr \[\w+\+0*(108|150|130)h\]', l): print('   vcall', l[10:])
    print('   calls:', ', '.join('%X%s x%d' % (t, '(' + KNOWN[t] + ')' if t in KNOWN else '', c) for t, c in sorted(calls.items())))
