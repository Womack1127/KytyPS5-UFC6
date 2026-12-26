# Builds the two changed copies of cs 1959d76251878d1d for the RX 580 test (issue #43).
# A: picture coordinates built straight from column and row, as signed numbers (no 16+16 packing).
# B: A, and the row is made a per-thread value (row + a per-thread 0) before it is used as a coordinate.
# C: both coordinates come from the standard pixel position input (gl_GlobalInvocationID.xy), as nearly every program does.
import sys, struct, subprocess
src, out = sys.argv[1], sys.argv[2]
text = open(src).read()

def once(t, old, new):
    assert t.count(old) == 1, (old, t.count(old))
    return t.replace(old, new)

def build(variant):
    t = text
    # ivec2 type, right behind the uvec2 type
    t = once(t, '%1055 = OpTypeVector %1 2\n', '%1055 = OpTypeVector %1 2\n       %4406 = OpTypeVector %180 2\n')
    xr, yr, xw, yw = '%2003', '%2004', '%4374', '%4372'      # column and row, 16 bits each: read side, write side
    if variant == 'b':
        # %84 thread x (0..63), %87 group x (0..29), %89 group y = row.  (thread & (group x >> 20)) is 0 at run time.
        t = once(t, '%89 = OpLoad %1 %88\n',
                 '%89 = OpLoad %1 %88\n'
                 '       %4409 = OpShiftRightLogical %1 %87 %1243\n'
                 '       %4410 = OpBitwiseAnd %1 %84 %4409\n'
                 '       %4411 = OpIAdd %1 %89 %4410\n'
                 '       %4412 = OpBitwiseAnd %1 %4411 %90\n')
        yr = yw = '%4412'
    if variant == 'c':
        # group size is 64x1x1, so gl_GlobalInvocationID.xy = (group x * 64 + thread x, group y): the same numbers.
        t = once(t, 'OpEntryPoint GLCompute %45 "main" %4 %5 %7\n', 'OpEntryPoint GLCompute %45 "main" %4 %5 %7 %4413\n')
        t = once(t, 'OpDecorate %5 BuiltIn LocalInvocationId\n',
                 'OpDecorate %5 BuiltIn LocalInvocationId\n               OpDecorate %4413 BuiltIn GlobalInvocationId\n')
        t = once(t, '%5 = OpVariable %3 Input\n', '%5 = OpVariable %3 Input\n       %4413 = OpVariable %3 Input\n')
        t = once(t, '%89 = OpLoad %1 %88\n',
                 '%89 = OpLoad %1 %88\n'
                 '       %4414 = OpLoad %2 %4413\n'
                 '       %4415 = OpVectorShuffle %1055 %4414 %4414 0 1\n'
                 '       %4416 = OpBitcast %4406 %4415\n')
        t = once(t, 'OpImageFetch %414 %2035 %2033 Lod %85\n', 'OpImageFetch %414 %2035 %4416 Lod %85\n')
        t = once(t, 'OpImageWrite %4405 %4383 %4402\n', 'OpImageWrite %4405 %4416 %4402\n')
    else:
      t = once(t, '%2033 = OpCompositeConstruct %1055 %2030 %2032\n',
               '%%4407 = OpCompositeConstruct %%1055 %s %s\n       %%2033 = OpBitcast %%4406 %%4407\n' % (xr, yr))
      t = once(t, '%4383 = OpCompositeConstruct %1055 %4380 %4382\n',
               '%%4408 = OpCompositeConstruct %%1055 %s %s\n       %%4383 = OpBitcast %%4406 %%4408\n' % (xw, yw))
    txt = '%s/%s.txt' % (out, variant); spv = '%s/%s.spv' % (out, variant)
    open(txt, 'w').write(t)
    subprocess.check_call(['spirv-as', '--preserve-numeric-ids', '--target-env', 'spv1.3', txt, '-o', spv])
    b = bytearray(open(spv, 'rb').read())
    b[8:12] = struct.pack('<I', 0)          # generator word as in the original
    open(spv, 'wb').write(b)
    subprocess.check_call(['spirv-val', '--target-env', 'vulkan1.3', '--uniform-buffer-standard-layout', spv])
    print(variant, len(b), 'bytes, bound', struct.unpack('<I', b[12:16])[0])

build('a'); build('b'); build('c')
