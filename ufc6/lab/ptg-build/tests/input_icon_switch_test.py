"""Auto prompts follow fresh input while preserving a persistent manual lock.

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

core.MenuTestKey.argtypes = [c.c_int, c.c_int]

def mode():
    result = core.MenuTestInputIconMode()
    return result & 15, bool(result & 16), result >> 8

try:
    core.MenuTestStart(window)
    pump(.6)
    if '--reload' in sys.argv:
        assert mode() == (1, False, 1), mode()
        core.MenuTestKey(0x41, 1)
        pump()
        raw(0, 0x1000)
        assert mode() == (1, False, 1), mode()
        print('PASS: manual PlayStation style and disabled auto detection persist after restart.')
    else:
        assert mode() == (1, True, 1), mode()
        raw(0, 0x1000)
        assert mode() == (0, True, 1), mode()
        core.MenuTestKey(0x41, 1)
        pump()
        assert mode() == (2, True, 1), mode()
        pump(.3)
        assert mode() == (2, True, 1), 'Held pad must not steal keyboard prompts'
        core.MenuTestKey(0x41, 0)
        raw(0, 0)
        raw(0, 0x2000)
        assert mode() == (0, True, 1), mode()
        raw(0, 0)
        core.MenuTestSonyIconInput()
        assert mode() == (1, True, 1), mode()
        # Open Appearance with the auto-detect row selected, then disable automatic mode.
        core.MenuTestCapturePage(18, 4, 8, 0)
        pump(.2)
        core.MenuTestButton(0x4000, 1)
        core.MenuTestButton(0x4000, 0)
        pump(.2)
        assert mode() == (1, False, 1), mode()
        core.MenuTestKey(0x42, 1)
        raw(0, 0x1000)
        assert mode() == (1, False, 1), mode()
        saved = (Path(sys.argv[1]) / 'ufc6-quit-menu.test.ini').read_text()
        assert 'ButtonIcons=PlayStation' in saved and 'AutoDetectInputIcons=0' in saved, saved
        print('PASS: live keyboard/XInput switching, held-input stability, Sony policy path and persistent manual lock.')
finally:
    u.DestroyWindow(window)
