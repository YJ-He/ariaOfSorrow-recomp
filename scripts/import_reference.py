#!/usr/bin/env python3
"""Fill the ref_jl column of the translation table with the matching text of the
Jiuliu (九柳) Chinese fan translation, read from the user's own patched JP ROM.

The patched ROM is Akatsuki no Minuet (JP, A2CJ). Its string table (972 entries
at 0x084D2D44) holds u16 code units: 0xF0xx are control codes (F00A end, F006
newline, F005 page, F004 close box, F009 indent, F002/F003/F007 + u16 argument),
everything else indexes the group's own 16x13 glyph font. jiuliu_charmap.tsv maps
each used code to the character (transcribed from the glyphs).

JP -> USA index mapping (verified by hand, see commit message):
  JP 0..33 -> US 1..34, JP 34 JP-only, JP 35..947 -> US 35..947, JP 948 JP-only,
  JP 949..951 -> US 948..950, JP 952..958 debug lines, JP 959..971 -> US 951..963.

Dialogue strings are split into pages on F005 and matched to the US pages by
speaker sequence (difflib), so ref_jl lines up with the S0012.p03 style keys of
extract_text.py.

Output is personal reference material derived from a fan translation; it stays
in assets/ (gitignored) and must not be redistributed.

Usage: import_reference.py <jp_cn_rom> <us_rom> <charmap.tsv> <table.tsv>
"""
import csv
import difflib
import struct
import sys

JP_TABLE = 0x4D2D44
US_TABLE = 0x506B38


def jp_to_us(i):
    if 0 <= i <= 33:
        return i + 1
    if 35 <= i <= 947:
        return i
    if 949 <= i <= 951:
        return i - 1
    if 959 <= i <= 971:
        return i - 8
    return None


def load_charmap(path):
    m = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            code, ch = line.rstrip("\r\n").split("\t")
            m[int(code, 16)] = ch
    return m


def jp_pages(rom, i, cmap):
    """[(speaker or None, text)] per page; text with line breaks removed."""
    p = struct.unpack_from("<I", rom, JP_TABLE + 4 * i)[0] - 0x08000000
    j = p + 2
    pages, cur, spk = [], [], None
    while True:
        c = struct.unpack_from("<H", rom, j)[0]
        if c == 0xF00A:
            break
        if c >> 8 == 0xF0:
            k = c & 0xFF
            if k in (2, 3, 7):
                arg = struct.unpack_from("<H", rom, j + 2)[0]
                if k == 3:
                    spk = arg
                j += 4
                continue
            if k == 5:
                pages.append((spk, "".join(cur)))
                cur = []
            j += 2
            continue
        cur.append(cmap.get(c, "〓"))
        j += 2
    if cur:
        pages.append((spk, "".join(cur)))
    return [(s, t.strip("　 ")) for s, t in pages if t.strip("　 ")]


def us_speakers(rom, i):
    """Speaker arg of each page of a US dialogue string (same split as extract_text.py)."""
    p = struct.unpack_from("<I", rom, US_TABLE + 4 * i)[0] - 0x08000000
    raw = rom[p + 2:rom.index(b"\n", p + 2)]
    out, spk, k, text = [], None, 0, False
    while k < len(raw):
        c = raw[k]
        if c in (2, 3, 7) and k + 1 < len(raw):
            if c == 3:
                spk = raw[k + 1]
            k += 2
            continue
        if c == 5:
            if text:
                out.append(spk)
            text = False
        elif c >= 0x20:
            text = True
        k += 1
    if text:
        out.append(spk)
    return out


def main():
    jp = open(sys.argv[1], "rb").read()
    us = open(sys.argv[2], "rb").read()
    cmap = load_charmap(sys.argv[3])
    table = sys.argv[4]
    with open(table, encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f, delimiter="\t"))
        fields = list(rows[0].keys())
    if "ref_jl" not in fields:
        fields.insert(fields.index("zh"), "ref_jl")

    ref = {}
    for i in range(972):
        u = jp_to_us(i)
        if u is None:
            continue
        pages = jp_pages(jp, i, cmap)
        if not pages:
            continue
        upages = us_speakers(us, u)
        if len(upages) <= 1 and len(pages) <= 1:
            ref["S%04d" % u] = pages[0][1]
            ref["S%04d.p01" % u] = pages[0][1]
            continue
        # match pages by speaker sequence; unmatched JP pages are appended to
        # the previous matched page so no reference text is lost
        sm = difflib.SequenceMatcher(None, [s for s, _ in pages], upages, autojunk=False)
        target = [None] * len(pages)
        for a, b, n in sm.get_matching_blocks():
            for k in range(n):
                target[a + k] = b + k
        last = 0
        for k, (spk, text) in enumerate(pages):
            t = target[k] if target[k] is not None else last
            last = t
            key = "S%04d.p%02d" % (u, t + 1)
            ref[key] = (ref[key] + " / " + text) if key in ref else text

    filled = 0
    for r in rows:
        r.setdefault("ref_jl", "")
        if r["key"] in ref:
            r["ref_jl"] = ref[r["key"]]
            filled += 1
    with open(table, "w", encoding="utf-8-sig", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields, delimiter="\t", lineterminator="\r\n")
        w.writeheader()
        w.writerows(rows)
    print("rows %d, ref filled %d" % (len(rows), filled))


if __name__ == "__main__":
    main()
