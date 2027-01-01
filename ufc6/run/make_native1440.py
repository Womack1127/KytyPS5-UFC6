# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# make_native1440.py <in-patch.json> <out-patch.json> [eboot] [WxH, default 2560x1440]
# UFC 6 01.006.000 native 1440p: the game's output (flip buffers, UI, final passes) at 2560x1440 instead
# of 1920x1080, and the 3D at render scale 1.0 of that (no 1080p downsample + monitor upscale).
# Site (eboot VA 0x3B46914): display size = 4K mode ? 3840x2160 : 1920x1080, stored at +0x15F0/+0x15F4
# (a Render-settings override at [rax+0x124] can replace it). Only the Full-HD pair changes:
#   mov ecx,780h -> mov ecx,0A00h ; mov edx,438h -> mov edx,5A0h  (same length).
# Render scale: the "Render scale (fixed)" mod's lea is pointed at the eboot float 1.0 (VA 0x94E3234).
# Every original byte is checked against the eboot before writing (python -I, eboot read-only).
import json, sys

SITE_VA = 0x3B46914
SITE_OFF = bytes.fromhex('BA000F0000B980070000BE70080000')  # mov edx,0F00h; mov ecx,780h; mov esi,870h
SITE_ON = bytes.fromhex('BA000F0000B9000A0000BE70080000')
SITE2_VA = 0x3B4692D
SITE2_OFF = bytes.fromhex('BA38040000')  # mov edx,438h
SITE2_ON = bytes.fromhex('BAA0050000')   # mov edx,5A0h
SCALE_DISP_ONE = '8BB59807'               # lea rdx,[rip+disp] -> float 1.0 at 0x94E3234


def eboot_bytes(path, va, n):
    sys.path.insert(0, r'<home>\Documents\UFC6-Cheats-source')
    import eb
    eb.load(path)
    return eb.rd(va, n)


def main():
    size = [a for a in sys.argv[1:] if a.replace('x', '', 1).isdigit() and 'x' in a]
    args = [a for a in sys.argv[1:] if a not in size]
    w, h = map(int, size[0].split('x')) if size else (2560, 1440)
    src, dst = args[0], args[1]
    eboot = args[2] if len(args) > 2 else r'<game>\eboot.bin'
    site_on = SITE_OFF[:6] + w.to_bytes(4, 'little') + SITE_OFF[10:]
    site2_on = SITE2_OFF[:1] + h.to_bytes(4, 'little')
    assert eboot_bytes(eboot, SITE_VA, len(SITE_OFF)) == SITE_OFF, 'output-size site differs'
    assert eboot_bytes(eboot, SITE2_VA, len(SITE2_OFF)) == SITE2_OFF, 'output-height site differs'
    patch = json.load(open(src))
    scale = [m for m in patch['mods'] if m['name'] == 'Render scale (fixed)']
    assert len(scale) == 1, 'no Render scale (fixed) mod'
    mem = scale[0]['memory'][0]
    on = mem['on']
    lea = on.index('488D15')
    mem['on'] = on[:lea + 6] + SCALE_DISP_ONE + on[lea + 14:]
    patch['mods'].append({'name': f'Output {w}x{h} (native {h}p)', 'type': 'checkbox', 'memory': [
        {'offset': hex(SITE_VA).upper().replace('0X', '0x'), 'off': SITE_OFF.hex().upper(), 'on': site_on.hex().upper()},
        {'offset': hex(SITE2_VA).upper().replace('0X', '0x'), 'off': SITE2_OFF.hex().upper(), 'on': site2_on.hex().upper()}]})
    json.dump(patch, open(dst, 'w'), indent=1)
    print(f'{dst}: {len(patch["mods"])} mods, render scale 1.0, output {w}x{h}')


if __name__ == '__main__':
    main()
