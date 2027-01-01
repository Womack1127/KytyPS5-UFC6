# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

"""Counts the records in a shader journal. Run: python -I count_journal.py <file> <magic length>"""
import struct, sys

data = open(sys.argv[1], "rb").read()
print("size", len(data), "start", data[:16])
# find the header length: magic (4..16 bytes), u32 version, u32 key length, key
for magic in range(4, 17):
    version, key_len = struct.unpack_from("<II", data, magic)
    if not (0 < version < 100 and 0 < key_len < 4096):
        continue
    off, count = magic + 8 + key_len, 0
    bodies = []
    while off + 12 <= len(data):
        size = struct.unpack_from("<I", data, off)[0]
        if not 0 < size <= 4 * 1024 * 1024 or off + 12 + size > len(data):
            break
        bodies.append(data[off + 12 : off + 12 + size])
        off += 12 + size
        count += 1
    if off == len(data):
        print("records", count, "version", version)
        import collections

        def stats(name, part):
            stages = collections.Counter(b[:4].hex() for b in part)
            print(name, "by stage", dict(stages), "identical copies", len(part) - len(set(part)))

        stats("first 1606", bodies[:1606])
        stats("appended after", bodies[1606:])
        old = set(bodies[:1606])
        print("appended that were already there:", sum(b in old for b in bodies[1606:]))
        break
