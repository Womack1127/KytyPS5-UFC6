# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# Read-only look into the running game ("UFC 6.exe"): finds objects by their vtable pointer.
# Opens the process with PROCESS_VM_READ | PROCESS_QUERY_INFORMATION only: nothing is written.
# Usage: python -I livescan.py <vtable va hex>
import ctypes, ctypes.wintypes as wt, struct, sys, time
k = ctypes.WinDLL('kernel32', use_last_error=True)
GUEST = 0x900000000
class MBI(ctypes.Structure):
    _fields_ = [('BaseAddress', ctypes.c_void_p), ('AllocationBase', ctypes.c_void_p), ('AllocationProtect', wt.DWORD),
                ('PartitionId', wt.WORD), ('RegionSize', ctypes.c_size_t), ('State', wt.DWORD), ('Protect', wt.DWORD), ('Type', wt.DWORD)]
class PE32(ctypes.Structure):
    _fields_ = [('dwSize', wt.DWORD), ('cntUsage', wt.DWORD), ('th32ProcessID', wt.DWORD), ('th32DefaultHeapID', ctypes.c_void_p),
                ('th32ModuleID', wt.DWORD), ('cntThreads', wt.DWORD), ('th32ParentProcessID', wt.DWORD), ('pcPriClassBase', wt.LONG),
                ('dwFlags', wt.DWORD), ('szExeFile', ctypes.c_wchar * 260)]
k.OpenProcess.restype = wt.HANDLE
k.CreateToolhelp32Snapshot.restype = wt.HANDLE
k.VirtualQueryEx.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.POINTER(MBI), ctypes.c_size_t]
k.VirtualQueryEx.restype = ctypes.c_size_t
k.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]

def pid_of(name):
    s = k.CreateToolhelp32Snapshot(2, 0)
    e = PE32(); e.dwSize = ctypes.sizeof(PE32); p = 0
    ok = k.Process32FirstW(wt.HANDLE(s), ctypes.byref(e))
    while ok:
        if e.szExeFile.lower() == name.lower():
            p = e.th32ProcessID
            break
        ok = k.Process32NextW(wt.HANDLE(s), ctypes.byref(e))
    k.CloseHandle(wt.HANDLE(s))
    return p

def open_game():
    p = pid_of('UFC 6.exe')
    if not p:
        return None
    return k.OpenProcess(0x0010 | 0x0400, False, p)      # VM_READ | QUERY_INFORMATION

def read(h, addr, n):
    buf = ctypes.create_string_buffer(n); got = ctypes.c_size_t(0)
    if not k.ReadProcessMemory(wt.HANDLE(h), ctypes.c_void_p(addr), buf, n, ctypes.byref(got)) or got.value != n:
        return None
    return buf.raw

def regions(h, lo=0x10000, hi=0x7fffffff0000):
    a = lo; m = MBI()
    while a < hi and k.VirtualQueryEx(wt.HANDLE(h), ctypes.c_void_p(a), ctypes.byref(m), ctypes.sizeof(m)):
        base = m.BaseAddress or 0; size = m.RegionSize
        if m.State == 0x1000 and (m.Protect & 0xff) in (0x04, 0x40) and not (m.Protect & 0x100):   # committed, read-write, no guard
            yield base, size
        a = base + size

def find_qword(h, value):
    pat = struct.pack('<Q', value); out = []; total = 0
    for base, size in regions(h):
        off = 0
        while off < size:
            n = min(4 << 20, size - off)
            d = read(h, base + off, n)
            if d:
                total += n
                i = d.find(pat)
                while i >= 0:
                    if i % 8 == 0:
                        out.append(base + off + i)
                    i = d.find(pat, i + 1)
            off += n
    return out, total

if __name__ == '__main__':
    h = open_game()
    if not h:
        print('UFC 6.exe is not running'); sys.exit(1)
    vt = int(sys.argv[1], 16); t0 = time.time()
    hits, total = find_qword(h, GUEST + vt)
    print('scanned %.1f GB in %.1f s; objects with vtable 0x%x: %d' % (total / 2**30, time.time() - t0, vt, len(hits)))
    for a in hits[:8]:
        print('  0x%x' % a)
