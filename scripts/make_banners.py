#!/usr/bin/env python3
"""Build Chinese area-name banners for the overlay.

The banner shown when entering an area for the first time is a 256x16 4bpp
picture (64 tiles, row-major 32x2) that sub_0800FE98 decompresses into VRAM
0x06006000; the game then scrolls it in with a wave effect and fades it out.
This script draws the Chinese area names in the same picture format, in the
style of the English art (white face, blue shading, short rules either side),
with the pixel font the rest of the overlay uses. The runtime swaps these in
right after the game has copied the English picture.

usage: make_banners.py <US rom> <zh_CN.tsv> <12px pixel font .ttf> <out .bin> [preview.png]
"""
import csv, struct, sys
from PIL import Image, ImageDraw, ImageFont

US_TABLE = 0x4F0FB8   # sUnk_084F0FB8: area -> English picture header
US_HDR0 = 0x260328    # headers 8 bytes apart, in this order:
SLOT_NAMES = ["Castle Corridor", "Chapel", "Study", "Dance Hall", "Inner Quarters",
              "Floating Garden", "Clock Tower", "Underground Reservoir",
              "Underground Cemetery", "Forbidden Area", "The Arena", "Top Floor",
              "Chaotic Realm"]
PAL = 0x266524        # banner palette (bank 12): 15 white, 14/12 blues, 4 light

FACE, SHADE, SHADE2, RULE_HI, RULE_LO = 0xF, 0xE, 0xC, 0x4, 0xC


# Area-name strings (place names) for each banner, by translation key.
NAME_KEYS = {"Clock Tower": "S0915", "Castle Corridor": "S0916", "Underground Reservoir": "S0917",
             "Top Floor": "S0918", "Dance Hall": "S0919", "Inner Quarters": "S0920", "Study": "S0921",
             "Chapel": "S0922", "Floating Garden": "S0923", "The Arena": "S0924",
             "Forbidden Area": "S0925", "Chaotic Realm": "S0926", "Underground Cemetery": "S0963"}


def zh_names(tsv):
    """English area name -> Chinese, from either the working or the slim table."""
    rows = list(csv.reader(open(tsv, encoding='utf-8-sig'), delimiter='\t'))
    hdr = [h.strip() for h in rows[0]]
    k, z = hdr.index('key'), hdr.index('zh')
    by_key = {r[k].strip(): r[z].strip() for r in rows[1:] if len(r) > z and r[z].strip()}
    return {en: by_key[key] for en, key in NAME_KEYS.items() if key in by_key}


def lz77(d, p):
    assert d[p] == 0x10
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


def english_art(us, hdr):
    """The English banner as a 16x256 palette-index grid."""
    # The decompressed stream starts with a 4-byte header before the tiles.
    tiles = lz77(us, struct.unpack_from('<I', us, hdr + 4)[0] - 0x08000000)[4:4 + 0x800]
    px = [[0] * 256 for _ in range(16)]
    for t in range(64):
        tx, ty = t % 32, t // 32
        for y in range(8):
            for x in range(8):
                b = tiles[t * 32 + y * 4 + x // 2]
                px[ty * 8 + y][tx * 8 + x] = (b >> 4) if x & 1 else (b & 15)
    return px


def draw(name, font, art):
    """Keep the English art (rules, dots) and replace only the lettering."""
    W, H = 256, 16
    px = [row[:] for row in art]
    # English lettering: columns lit in the rows the rules never use.
    cols = [x for x in range(W) for y in list(range(0, 6)) + list(range(10, 16)) if art[y][x]]
    enL, enR = min(cols), max(cols)
    # Letters reach into the rule rows a few pixels past that box (serifs,
    # shading); the rules stop ~8px short of the lettering, so clear 5px more.
    for y in range(H):
        for x in range(max(0, enL - 5), min(W, enR + 6)):
            px[y][x] = 0

    # Spread the characters over the English lettering's span (wider gaps
    # than the font's), so the rules keep their US length and spacing.
    chars = list(name)
    probe = ImageDraw.Draw(Image.new('1', (1, 1)))
    widths = [probe.textlength(c, font=font) for c in chars]
    span = enR - enL + 1
    gap = 0.0
    if len(chars) > 1:
        gap = max(0.0, min(8.0, (span - sum(widths)) / (len(chars) - 1)))
    total = sum(widths) + gap * (len(chars) - 1)
    ink = Image.new('1', (W, H), 0)
    d = ImageDraw.Draw(ink)
    l, t, r, b = d.textbbox((0, 0), name, font=font)
    th = b - t
    cx = (enL + enR + 1) / 2.0
    x = cx - total / 2.0
    y0 = round(7.5 - th / 2) - t   # face centred on the side rules (rows 6-9)
    for c, w in zip(chars, widths):
        d.text((round(x), y0), c, font=font, fill=1)
        x += w + gap
    # Italic like the English art: lean the face right, 1px every 3 rows
    # (bottom row unshifted), and re-centre for the extra width.
    base = y0 + t + th - 1
    lean = lambda y: max(0, (base - y)) // 3
    shift = lean(y0 + t) // 2
    sheared = Image.new('1', (W, H), 0)
    for y in range(H):
        for xx in range(W):
            if ink.getpixel((xx, y)):
                nx = xx + lean(y) - shift
                if 0 <= nx < W: sheared.putpixel((nx, y), 1)
    ink = sheared
    zl, zr = int(cx - total / 2.0), int(cx + total / 2.0)
    # Chinese wider than the English: pull the rules back to keep the gap.
    gap_px = 8
    for y in range(H):
        for xx in list(range(max(0, zl - gap_px), enL)) + list(range(enR + 1, min(W, zr + gap_px + 1))):
            px[y][xx] = 0
    on = lambda x, y: 0 <= x < W and 0 <= y < H and ink.getpixel((x, y))
    for y in range(H):
        for x in range(max(0, zl - 2), min(W, zr + 4)):
            if on(x, y): px[y][x] = FACE
            elif on(x - 1, y - 1): px[y][x] = SHADE
            elif on(x - 1, y - 2) or on(x, y - 1): px[y][x] = SHADE2
    return px


def to_tiles(px):
    out = bytearray(0x800)
    for t in range(64):
        tx, ty = t % 32, t // 32
        for y in range(8):
            for x in range(0, 8, 2):
                lo = px[ty * 8 + y][tx * 8 + x]; hi = px[ty * 8 + y][tx * 8 + x + 1]
                out[t * 32 + y * 4 + x // 2] = lo | (hi << 4)
    return out


def main():
    us = open(sys.argv[1], 'rb').read()
    names = zh_names(sys.argv[2])
    font = ImageFont.truetype(sys.argv[3], 12)
    blob, prev = bytearray(), []
    for area in range(13):
        hdr = struct.unpack_from('<I', us, US_TABLE + 4 * area)[0] - 0x08000000
        en = SLOT_NAMES[(hdr - US_HDR0) // 8]
        zh = names.get(en, en)
        px = draw(zh, font, english_art(us, hdr))
        blob += to_tiles(px)
        prev.append((en, zh, px))
    open(sys.argv[4], 'wb').write(blob)
    print("wrote %d banners: %s" % (len(prev), ", ".join("%s=%s" % (e, z) for e, z, _ in prev)))
    if len(sys.argv) > 5:
        pal = [((c & 31) * 255 // 31, ((c >> 5) & 31) * 255 // 31, ((c >> 10) & 31) * 255 // 31)
               for c in struct.unpack_from('<16H', us, PAL)]
        im = Image.new('RGB', (256, 18 * len(prev)), (30, 30, 50))
        for k, (_, _, px) in enumerate(prev):
            for y in range(16):
                for x in range(256):
                    if px[y][x]: im.putpixel((x, k * 18 + y), pal[px[y][x]])
        im.resize((im.width * 3, im.height * 3), Image.NEAREST).save(sys.argv[5])


if __name__ == '__main__':
    main()
