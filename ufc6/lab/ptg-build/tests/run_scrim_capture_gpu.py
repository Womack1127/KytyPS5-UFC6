"""Real Vulkan regression: clean capture versus final GPU grid/menu capture.

Run after building dist/quit_menu_test.dll. Uses an isolated fixture process;
does not attach to or patch the user's game. The directory provider is replaced
so the real PNG encoder writes only inside the isolated test workspace.
"""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
from PIL import Image, ImageChops, ImageStat

root = Path(__file__).resolve().parents[1]
out = root / '.build/scrim-capture-check'
out.mkdir(parents=True, exist_ok=True)
os.environ.setdefault('ZIG_GLOBAL_CACHE_DIR', str(root/'.build/zig-global'))
os.environ.setdefault('ZIG_LOCAL_CACHE_DIR', str(root/'.build/zig-local'))
shutil.copy2(root/'dist/quit_menu_test.dll', out/'version.dll')
manifest = json.loads((root/'src/ufc6_menu_layer.json').read_text())
manifest['layer']['name'] = 'VK_LAYER_UFC6_scrim_capture'
manifest['layer'].pop('disable_environment', None)
(out/'ufc6_menu_layer.json').write_text(json.dumps(manifest))
(out/'ufc6-quit-menu.test.ini').write_text('[Menu]\nLayoutStyle=11\nThemeChoice=6\nBoxStyle=3\nMasterPreset=14\nScrimMode=1\nScrimOpacity=60\nScrimPreset=0\n')
zig = str(root/'.tools/ziglang/zig.exe')
base = [zig, 'cc', '-target', 'x86_64-windows-gnu', '-O2', '-Ivendor/vulkan-headers/include']
subprocess.run(base + ['-shared', '-Isrc', 'src/vulkan_menu_layer.c', 'src/screenshot_png.c', 'tests/screenshot_workspace_fixture.c', 'src/vulkan_layer.def', '-lkernel32', '-luser32', '-lole32', '-lwindowscodecs', '-luuid', '-lshell32', '-o', str(out/'ufc6_menu_layer.dll')], cwd=root, check=True)
subprocess.run(base + ['tests/vulkan_scrim_capture_test.c', '-luser32', '-lkernel32', '-o', str(out/'UFC 6.exe')], cwd=root, check=True)
env = os.environ.copy()
env['DISABLE_VK_LAYER_UFC6_quit_menu'] = '1'
env['VK_LOADER_LAYERS_DISABLE'] = '~implicit~'
subprocess.run([str(out/'UFC 6.exe')], cwd=out, env=env, check=True)
clean, first, second = [Image.open(out/f'scrim-capture-{i}.png').convert('RGB') for i in range(3)]
band = (0, clean.height-50, clean.width, clean.height)
assert ImageStat.Stat(clean.crop(band)).var == [0, 0, 0], 'Clean screenshot contains overlay pixels'
assert ImageChops.difference(clean.crop(band), first.crop(band)).getbbox(), 'GPU grid/backdrop missing outside menu'
assert ImageChops.difference(first.crop(band), second.crop(band)).getbbox() is None, 'Backdrop differs between identical frames'
print('PASS: clean pixels preserved; final GPU grid/backdrop captured outside menu, including concurrent startup probing.')
print('Layer SHA-256:', hashlib.sha256((out/'ufc6_menu_layer.dll').read_bytes()).hexdigest())

# Southpaw's launcher and engine use the same filename. Exercise the generic
# host path with an actual SDL-class window rather than widening all processes.
subprocess.run(base + ['-DUFC6_GENERIC_HOST_FIXTURE', 'tests/vulkan_scrim_capture_test.c', '-luser32', '-lkernel32', '-o', str(out/'southpaw.exe')], cwd=root, check=True)
subprocess.run([str(out/'southpaw.exe')], cwd=out, env=env, check=True)
generic = Image.open(out/'scrim-capture-1.png').convert('RGB')
assert ImageChops.difference(clean.crop(band), generic.crop(band)).getbbox(), 'Southpaw SDL host did not render the overlay backdrop'
print('PASS: Southpaw filename with a visible SDL game window renders the shared overlay.')
