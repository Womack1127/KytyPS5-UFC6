"""XInput-only controllers must open the overlay without Guide/native hooks.

Run with an isolated fixture directory containing quit_menu_test.dll and a
ufc6-quit-menu.test.ini with GuideButtonOpensMenu=0, ControllerAccess=Either.
"""
import ctypes as c
from ctypes import wintypes as w
from pathlib import Path
import sys
import time

u = c.WinDLL('user32')
k = c.WinDLL('kernel32')
u.CreateWindowExW.argtypes = [w.DWORD, w.LPCWSTR, w.LPCWSTR, w.DWORD,
                            c.c_int, c.c_int, c.c_int, c.c_int,
                            w.HWND, w.HMENU, w.HINSTANCE, c.c_void_p]
u.CreateWindowExW.restype = w.HWND
k.GetModuleHandleW.argtypes = [w.LPCWSTR]
k.GetModuleHandleW.restype = w.HMODULE
u.PeekMessageW.argtypes = [c.POINTER(w.MSG), w.HWND, w.UINT, w.UINT, w.UINT]
u.DestroyWindow.argtypes = [w.HWND]

def pump(seconds=.1):
    deadline = time.monotonic() + seconds
    msg = w.MSG()
    while time.monotonic() < deadline:
        while u.PeekMessageW(c.byref(msg), None, 0, 0, 1):
            u.TranslateMessage(c.byref(msg))
            u.DispatchMessageW(c.byref(msg))
        time.sleep(.005)

window = u.CreateWindowExW(0, 'STATIC', 'XInput opening fixture', 0,
                          0, 0, 570, 372, None, None, k.GetModuleHandleW(None), None)
assert window
core = c.CDLL(str(Path(sys.argv[1]).resolve() / 'quit_menu_test.dll'))
core.MenuTestStart.argtypes = [w.HWND]
core.MenuTestRawPad.argtypes = [c.c_int, c.c_int, c.c_int]

def raw(slot, buttons):
    core.MenuTestRawPad(slot, buttons, 1)
    pump()

def visible():
    return bool(core.MenuTestSnapshot() & 256)

try:
    core.MenuTestStart(window)
    pump(.6)
    assert not core.MenuTestGuideEnabled(), 'Fixture must disable Guide'
    assert not visible()
    raw(0, 0x100)  # LB on one controller, RB+Menu on another
    raw(1, 0x210)
    pump(.9)
    assert not visible(), 'Must not combine controllers into an opening chord'
    raw(0, 0)
    raw(1, 0)
    raw(0, 0x310)  # LB+RB+Menu entirely through XInput
    pump(.9)
    assert visible(), 'XInput-only hold must open without Guide'
    assert core.MenuTestPlayer() == 1
    raw(0, 0)
    core.MenuTestToggle()
    pump()
    assert not visible()
    raw(1, 0x310)
    pump(.9)
    assert visible() and core.MenuTestPlayer() == 2
    print('PASS: XInput-only opening for either controller; split chords rejected; Guide disabled.')
finally:
    u.DestroyWindow(window)
