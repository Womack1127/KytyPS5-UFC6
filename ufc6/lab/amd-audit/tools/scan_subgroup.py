import struct, sys
from pathlib import Path
# scan_subgroup.py SPV... : prints subgroup-related capabilities / builtins per SPIR-V file ("none" = wave-size agnostic)
SUB_CAPS = {61: 'GroupNonUniform', 62: 'Vote', 63: 'Arithmetic', 64: 'Ballot', 65: 'Shuffle', 66: 'ShuffleRelative',
            67: 'Clustered', 68: 'Quad', 4423: 'SubgroupBallotKHR', 4431: 'SubgroupVoteKHR', 18: 'Groups'}
SUB_BUILTINS = {36: 'SubgroupSize', 37: 'NumSubgroups', 40: 'SubgroupId', 41: 'SubgroupLocalInvocationId',
                4416: 'SubgroupEqMask', 4417: 'SubgroupGeMask', 4418: 'SubgroupGtMask', 4419: 'SubgroupLeMask', 4420: 'SubgroupLtMask'}


def scan(words):
    assert words[0] == 0x07230203, 'not SPIR-V'
    found, i = [], 5
    while i < len(words):
        n, op = words[i] >> 16, words[i] & 0xffff
        assert n > 0, 'bad word count'
        if op == 17 and words[i + 1] in SUB_CAPS:                                # OpCapability
            found.append('cap:' + SUB_CAPS[words[i + 1]])
        if op == 71 and n >= 4 and words[i + 2] == 11 and words[i + 3] in SUB_BUILTINS:  # OpDecorate BuiltIn
            found.append('builtin:' + SUB_BUILTINS[words[i + 3]])
        i += n
    return found


def demo():
    hdr = [0x07230203, 0x10000, 0, 10, 0]
    assert scan(hdr + [(2 << 16) | 17, 1]) == []                                  # Shader cap only
    assert scan(hdr + [(2 << 16) | 17, 64]) == ['cap:Ballot']
    assert scan(hdr + [(4 << 16) | 71, 5, 11, 36]) == ['builtin:SubgroupSize']


demo()
for p in sys.argv[1:]:
    b = Path(p).read_bytes()
    f = scan(list(struct.unpack('<%dI' % (len(b) // 4), b)))
    print(Path(p).name, ' '.join(sorted(set(f))) or 'none')
