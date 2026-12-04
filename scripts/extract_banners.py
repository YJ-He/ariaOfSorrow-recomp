#!/usr/bin/env python3
"""Extract the Chinese area-name banners from the 九柳 Chinese ROM.

The banner shown when entering an area for the first time is a picture
(64 tiles, 256x16, 4bpp, LZ77) chosen by sub_0800FE98. The 九柳 translation
(based on the Japanese release) redrew these pictures in Chinese; this script
decompresses them from *your* copy of that ROM and writes them in the US
game's area order, for the overlay to put in VRAM in place of the English art.

usage: extract_banners.py <九柳 CN rom> <US rom> <out .bin>
"""
import struct, sys

US_TABLE = 0x4F0FB8        # sUnk_084F0FB8: 13 header pointers (English)
US_HDR0 = 0x260328         # first English header; headers are 8 bytes apart
CN_HDR0 = 0x23D9F4         # first banner header in the 九柳 ROM (16 entries)
# English header slot (address order) -> 九柳 entry. Slots 0-10 match 1:1;
# Top Floor and Chaotic Realm are entries 14 and 15 in the Japanese order.
SLOT_TO_CN = list(range(11)) + [14, 15]


def lz77(d, p):
    assert d[p] == 0x10, "not LZ77 at %#x" % p
    size = struct.unpack_from('<I', d, p)[0] >> 8
    out = bytearray(); p += 4
    while len(out) < size:
        flags = d[p]; p += 1
        for _ in range(8):
            if len(out) >= size: break
            if flags & 0x80:
                v = (d[p] << 8) | d[p + 1]; p += 2
                n, disp = (v >> 12) + 3, (v & 0xFFF) + 1
                for _ in range(n): out.append(out[-disp])
            else:
                out.append(d[p]); p += 1
            flags = (flags << 1) & 0xFF
    return bytes(out)


def main():
    cn = open(sys.argv[1], 'rb').read()
    us = open(sys.argv[2], 'rb').read()
    out = bytearray()
    for area in range(13):
        hdr = struct.unpack_from('<I', us, US_TABLE + 4 * area)[0] - 0x08000000
        slot = (hdr - US_HDR0) // 8
        h = CN_HDR0 + 8 * SLOT_TO_CN[slot]
        assert cn[h:h + 4] == b'\x01\x04\x10\x04', "unexpected header at %#x" % h
        tiles = lz77(cn, struct.unpack_from('<I', cn, h + 4)[0] - 0x08000000)[4:4 + 0x800].ljust(0x800, b'\0')  # 4-byte header precedes the tiles
        out += tiles
    open(sys.argv[3], 'wb').write(out)
    print("wrote %d banners to %s" % (len(out) // 0x800, sys.argv[3]))


if __name__ == '__main__':
    main()
