# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# Disassembles guest code from the eboot with MSVC's dumpbin (no other disassembler on this PC).
# Usage: python -I dis.py <eboot> <va hex> <bytes> [grep]
# Addresses are shown as eboot VAs; rip-relative targets that are strings are annotated.
import sys, os, re, subprocess
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import eb
VCVARS = r'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
def dis(va, n):
    here = os.path.dirname(os.path.abspath(__file__))
    obj = os.path.join(here, '_dis.obj')
    eb.coff(va, n, obj)
    cmd = 'call "%s" >nul && dumpbin /nologo /DISASM:NOBYTES "%s"' % (VCVARS, obj)
    out = subprocess.run(cmd, shell=True, capture_output=True, text=True).stdout
    lines = []
    for l in out.splitlines():
        m = re.match(r'\s+([0-9A-F]{16}): (.*)', l)
        if not m: continue
        a = int(m.group(1), 16) + va
        text = m.group(2)
        def fix(mm):
            t = (int(mm.group(1), 16) + va) & 0xFFFFFFFFFFFFFFFF
            note = ''
            if t >= eb.SEGS[1][0]:
                s = eb.cstr(t, 80)
                if s and len(s) >= 4 and all(32 <= ord(c) < 127 for c in s): note = ' "%s"' % s
            return '%Xh%s' % (t, note)
        text = re.sub(r'(?<=\[)([0-9A-F]{16})h(?=\])', fix, text)
        text = re.sub(r'^((?:call|j\w+)\s+)([0-9A-F]{16})$', lambda mm: mm.group(1) + '%X' % ((int(mm.group(2), 16) + va) & 0xFFFFFFFFFFFFFFFF), text)
        lines.append('%08X: %s' % (a, text))
    return lines
if __name__ == '__main__':
    eb.load(sys.argv[1])
    va = int(sys.argv[2], 16); n = int(sys.argv[3], 0)
    pat = re.compile(sys.argv[4]) if len(sys.argv) > 4 else None
    for l in dis(va, n):
        if pat is None or pat.search(l): print(l)
