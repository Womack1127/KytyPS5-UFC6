import collections
import sys

# usage: python -I walk.py <cas> : walks Frostbite block headers over the whole file, resyncing over
# raw entries, and tallies codecs. Header: [flags u8][dsize u24 BE][codec u8][0x7N u8][csize u16 BE],
# csize = (N << 16) | u16 (so 0x74 0000 = 0x40000).


def parse(h):
    if len(h) < 8 or h[0] != 0 or h[5] & 0xF0 != 0x70:
        return None
    dsize = int.from_bytes(h[1:4], "big")
    csize = ((h[5] & 0x0F) << 16) | int.from_bytes(h[6:8], "big")
    codec = h[4]
    if not 0 < dsize <= 0x40000 or csize == 0 or csize > 0x40000:
        return None
    if codec == 0 and csize != dsize:
        return None
    return codec, dsize, csize


def main():
    path = sys.argv[1]
    data = open(path, "rb").read()
    size = len(data)
    tally = collections.Counter()
    dbytes = collections.Counter()
    first = {}
    pos, gaps, gap_bytes = 0, 0, 0
    while pos + 8 <= size:
        p = parse(data[pos:pos + 8])
        nxt = pos + 8 + p[2] if p else 0
        if p and (nxt + 8 > size or parse(data[nxt:nxt + 8]) or data[nxt:nxt + 8] == bytes(8)):
            tally[p[0]] += 1
            dbytes[p[0]] += p[1]
            first.setdefault(p[0], (pos, data[pos + 8:pos + 16].hex()))
            pos = nxt
            continue
        # Resync: next offset whose header and the following header both parse.
        start = pos
        pos += 1
        while pos + 8 <= size:
            q = parse(data[pos:pos + 8])
            if q:
                n2 = pos + 8 + q[2]
                if n2 + 8 > size or parse(data[n2:n2 + 8]):
                    break
            pos += 1
        gaps += 1
        gap_bytes += pos - start
    print(f"{path}: {size / 2**20:.0f} MiB, gaps {gaps} ({gap_bytes / 2**20:.1f} MiB)")
    for codec, n in sorted(tally.items()):
        print(f"  codec {codec:#04x}: {n} blocks, {dbytes[codec] / 2**20:.0f} MiB out, first at {first[codec][0]:#x} data {first[codec][1]}")


main()
