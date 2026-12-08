# rec.py (journal format 10) <PPSA23566.shaders> <hash hex>: the buffer specialization (packed stride, format, swizzle) of a compute record
import struct, sys
b = open(sys.argv[1], 'rb').read(); want = int(sys.argv[2], 16)
assert b[:8] == b'KYTYSHDR'
o = 8
def w():
    global o; v = struct.unpack_from('<I', b, o)[0]; o += 4; return v
assert w() == 10
kl = w(); o += kl
n = 0
while o + 12 <= len(b):
    size = w(); o += 8; end = o + size
    stage = w(); h = w() | (w() << 32); pds = w(); udb = w(); udc = w(); ws = w()
    for _ in range(2):
        c = w(); o += 4 * c
    if h == want and o < end:
        nb = w()
        print(f'record {n} stage {stage} push_start {pds} user_data {udb}+{udc} wave {ws} buffers {nb}')
        for i in range(nb):
            ps, fmt, sw, z, ir, imo, isi = [w() for _ in range(7)]
            print(f'  b{i}: packed_stride=0x{ps:x} stride={ps & 0x3fff} format={fmt} swizzle=0x{sw:x} zero_oob={z}')
    o = end; n += 1
