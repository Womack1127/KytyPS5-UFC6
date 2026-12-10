"""Repair config writes must happen after the fake Qt launcher's final flush."""
import ctypes as c
from ctypes import wintypes as w
import os
from pathlib import Path
import subprocess
import sys
import time
import uuid

root = Path(sys.argv[1]).resolve()
root.mkdir(parents=True, exist_ok=True)
ini = root / 'brotsKytyPS5/settings/Kyty.ini'
ini.parent.mkdir(parents=True)
ini.write_text('[GameConfigurations]\n1\\game_path=E:/PPSA23566\n1\\readback_linear_images=false\n1\\custom_settings=false\nsize=1\n')
os.environ['LOCALAPPDATA'] = str(root)
env = dict(os.environ)
k = c.WinDLL('kernel32', use_last_error=True)
u = c.WinDLL('user32')
k.CreateEventW.argtypes = [c.c_void_p, w.BOOL, w.BOOL, w.LPCWSTR]
k.CreateEventW.restype = w.HANDLE
k.WaitForSingleObject.argtypes = [w.HANDLE, w.DWORD]
k.CloseHandle.argtypes = [w.HANDLE]
u.FindWindowW.argtypes = [w.LPCWSTR, w.LPCWSTR]
u.FindWindowW.restype = w.HWND
u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
launcher = subprocess.Popen([str(root / 'southpaw.exe'), 'launcher'], env=env, creationflags=subprocess.CREATE_NO_WINDOW)
helper = None
try:
    until = time.monotonic() + 10
    while not (root / 'pids.txt').exists():
        assert time.monotonic() < until
        time.sleep(.03)
    parent, game = (root / 'pids.txt').read_text().split()
    event = 'Local\\UFC6AvatarRepair_' + uuid.uuid4().hex
    ready = k.CreateEventW(None, True, False, event)
    assert ready
    helper = subprocess.Popen([str(root / 'ufc6_menu_restart.exe'), '--southpaw-avatar', game, parent, '1', event], env=env, creationflags=subprocess.CREATE_NO_WINDOW)
    assert k.WaitForSingleObject(ready, 10000) == 0
    k.CloseHandle(ready)
    # Before normal game closure, the helper must not change any settings.
    assert 'readback_linear_images=false' in ini.read_text()
    window = u.FindWindowW('SouthpawAvatarFixture', 'Avatar game fixture')
    assert window and u.PostMessageW(window, 0x10, 0, 0)
    assert helper.wait(15) == 0
    assert launcher.wait(2) == 0
    settings = ini.read_text()
    assert 'FlushedBeforeRepair=yes' in settings
    assert 'readback_linear_images=true' in settings and 'custom_settings=true' in settings
    assert (root / 'ufc6-avatar-readback.state').exists()
    until = time.monotonic() + 3
    while not (root / 'relaunched.txt').exists():
        assert time.monotonic() < until
        time.sleep(.03)
    print('PASS: helper waits for game, closes only its verified launcher, writes after Qt flush, and relaunches Southpaw.')
    # Ordinary Restart launches the same game arguments without rewriting settings.
    before = ini.read_bytes()
    game_process = subprocess.Popen([str(root / 'southpaw.exe'), 'game'], env=env, creationflags=subprocess.CREATE_NO_WINDOW)
    values = ['E:/game folder/eboot.bin', 'a"quoted value', 'trailing\\', 'ação']
    command = subprocess.list2cmdline([str(root / 'southpaw.exe'), 'record', *values])
    event = 'Local\\UFC6AvatarRepair_' + uuid.uuid4().hex
    ready = k.CreateEventW(None, True, False, event)
    helper = subprocess.Popen([str(root / 'ufc6_menu_restart.exe'), '--southpaw-restart', str(game_process.pid), '0', '-1', event, command], env=env, creationflags=subprocess.CREATE_NO_WINDOW)
    assert k.WaitForSingleObject(ready, 10000) == 0
    k.CloseHandle(ready)
    until = time.monotonic() + 5
    while not (window := u.FindWindowW('SouthpawAvatarFixture', 'Avatar game fixture')):
        assert time.monotonic() < until
        time.sleep(.03)
    assert u.PostMessageW(window, 0x10, 0, 0)
    assert helper.wait(15) == 0
    until = time.monotonic() + 5
    record = root / 'restarted-args.txt'
    while not record.exists():
        assert time.monotonic() < until
        time.sleep(.03)
    assert record.read_bytes().decode('utf-16-le').splitlines() == values
    assert ini.read_bytes() == before
    print('PASS: ordinary Southpaw restart preserves spaces, quotes, slashes and Unicode arguments without changing native settings.')
    # Repair Finish and Start must relaunch the game, replacing the old CLI override.
    for mode, expected in [('0', 'false'), ('1', 'true'), ('0', 'false')]:
        record.unlink()
        game_process = subprocess.Popen([str(root / 'southpaw.exe'), 'game'], env=env, creationflags=subprocess.CREATE_NO_WINDOW)
        command = subprocess.list2cmdline([str(root / 'southpaw.exe'), 'record', *values, '--readback-linear-images', 'true' if mode == '0' else 'false'])
        event = 'Local\\UFC6AvatarRepair_' + uuid.uuid4().hex
        ready = k.CreateEventW(None, True, False, event)
        helper = subprocess.Popen([str(root / 'ufc6_menu_restart.exe'), '--southpaw-avatar', str(game_process.pid), '0', mode, event, command], env=env, creationflags=subprocess.CREATE_NO_WINDOW)
        assert k.WaitForSingleObject(ready, 10000) == 0
        k.CloseHandle(ready)
        until = time.monotonic() + 5
        while not (window := u.FindWindowW('SouthpawAvatarFixture', 'Avatar game fixture')):
            assert time.monotonic() < until
            time.sleep(.03)
        assert u.PostMessageW(window, 0x10, 0, 0)
        assert helper.wait(15) == 0
        until = time.monotonic() + 5
        while not record.exists() or not record.stat().st_size:
            assert time.monotonic() < until
            time.sleep(.03)
        assert record.read_bytes().decode('utf-16-le').splitlines() == [*values, '--readback-linear-images', expected]
        assert ('readback_linear_images=' + expected) in ini.read_text()
    assert not (root / 'ufc6-avatar-readback.state').exists()
    print('PASS: repair Finish/Start/Finish relaunches the game with restored/temporary readback flags, preserving other launch arguments.')
finally:
    for title in ['Avatar game fixture', 'Avatar launcher fixture']:
        window = u.FindWindowW('SouthpawAvatarFixture', title)
        if window:
            u.PostMessageW(window, 0x10, 0, 0)
