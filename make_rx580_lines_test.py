# Test copies of cs 1959d76251878d1d for the RX 580 lines (issue #43), made from variant a (= rx580-2, the one whose
# picture the player confirmed: picture coordinates built straight from column and row).
#   gd: the grain texture is read at one fixed place, and the dither noise is a constant (no pattern from either)
#   i : the program writes the scene picture it was given, pixel for pixel, and nothing else
#   g : only the grain texture is read at one fixed place
import sys, struct, subprocess
src, out = sys.argv[1], sys.argv[2]
text = open(src).read()

def once(t, old, new):
    assert t.count(old) == 1, (old, t.count(old))
    return t.replace(old, new)

def grain(t):
    return once(t, '%3718 = OpCompositeConstruct %421 %3716 %3717\n', '%3718 = OpCompositeConstruct %421 %1010 %1010\n')

def dither(t):
    for a, b in (('4258', '4250'), ('4259', '4253'), ('4260', '4256')):
        t = once(t, '%%%s = OpFAdd %%26 %%4257 %%%s\n' % (a, b), '%%%s = OpFAdd %%26 %%4257 %%1010\n' % a)
    return t

def scene(t):
    return once(t, 'OpImageWrite %4405 %4383 %4402\n',
                '%4420 = OpAccessChain %422 %31 %85\n'
                '       %4421 = OpLoad %27 %4420\n'
                '       %4422 = OpImageFetch %414 %4421 %4383 Lod %85\n'
                '               OpImageWrite %4405 %4383 %4422\n')

for name, fn in (('gd', lambda t: dither(grain(t))), ('i', scene), ('g', grain)):
    t = fn(text)
    txt = '%s/%s.txt' % (out, name); spv = '%s/%s.spv' % (out, name)
    open(txt, 'w').write(t)
    subprocess.check_call(['spirv-as', '--preserve-numeric-ids', '--target-env', 'spv1.3', txt, '-o', spv])
    b = bytearray(open(spv, 'rb').read())
    b[8:12] = struct.pack('<I', 0)          # generator word as in the original
    open(spv, 'wb').write(b)
    subprocess.check_call(['spirv-val', '--target-env', 'vulkan1.3', '--uniform-buffer-standard-layout', spv])
    print(name, len(b), 'bytes, bound', struct.unpack('<I', b[12:16])[0])
