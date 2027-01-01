# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

import struct
d=open(r'<game>\eboot.bin','rb')
for v,s,o in [(0x0,0x7ee9cdc,0x402d0),(0x7eec000,0x18c3b24,0x7f365d0)]:
    t=0x1B57C96+19+0x0798BFAF
    if v<=t<v+s:
        d.seek(o+t-v); b=d.read(16); print(hex(t), struct.unpack('<4f',b))
