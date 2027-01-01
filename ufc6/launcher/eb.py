# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# UFC 6 eboot.bin 01.005/01.006 (PS5 SELF) helpers. The eboot is data: it is only read here.
# Usage as a module:  import eb; eb.load(path)
import re, sys, struct
SEGS = [(0x0, 0x7ee9cdc, 0x402d0), (0x7eec000, 0x18c3b24, 0x7f365d0),
        (0x97b0000, 0x592270, 0x97fcda0), (0x9d44000, 0xfd7c0, 0x9d8f810)]
D = b''
def load(path):
    global D
    D = open(path, 'rb').read()
    return D
def va2off(va):
    for v, s, o in SEGS:
        if v <= va < v + s: return o + (va - v)
def off2va(off):
    for v, s, o in SEGS:
        if o <= off < o + s: return v + (off - o)
def rd(va, n):
    o = va2off(va); return D[o:o + n]
def cstr(va, limit=200):
    o = va2off(va)
    if o is None: return None
    e = D.find(b'\0', o, o + limit)
    return D[o:e].decode('latin-1') if e > o else None
def strings(pattern, minlen=4):
    """(va, text) of every NUL-terminated ASCII string matching the regex, in all segments."""
    out = []
    rx = re.compile(rb'[\x20-\x7e]{%d,300}\x00' % minlen)
    pat = re.compile(pattern)
    for v, s, o in SEGS[1:]:
        for m in rx.finditer(D, o, o + s):
            t = m.group()[:-1].decode('latin-1')
            if pat.search(t): out.append((off2va(m.start()), t))
    return out
def lea_refs(target_va, code=SEGS[0]):
    """VAs of 'lea r64,[rip+disp32]' instructions in the code segment whose target is target_va."""
    v, s, o = code
    out = []
    for modrm in (0x05, 0x0d, 0x15, 0x1d, 0x25, 0x2d, 0x35, 0x3d):
        for rex in (0x48, 0x4c):
            pre = bytes([rex, 0x8d, modrm])
            i = o
            while True:
                i = D.find(pre, i, o + s)
                if i < 0: break
                va = v + (i - o)
                disp = struct.unpack_from('<i', D, i + 3)[0]
                if va + 7 + disp == target_va: out.append(va)
                i += 1
    return sorted(out)
def coff(va, n, path):
    """Writes n bytes of code at va as a minimal AMD64 COFF object, for 'dumpbin /DISASM'."""
    raw = rd(va, n)
    hdr = struct.pack('<HHIIIHH', 0x8664, 1, 0, 0, 0, 0, 0)
    sec = b'.text\0\0\0' + struct.pack('<IIIIIIHHI', 0, 0, len(raw), 20 + 40, 0, 0, 0, 0, 0x60500020)
    open(path, 'wb').write(hdr + sec + raw)
