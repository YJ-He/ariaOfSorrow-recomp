#!/usr/bin/env python3
"""Extract the English text of Castlevania: Aria of Sorrow (USA) into a
translation table (TSV) for the AriaRecomp Chinese overlay.

Source: the master string pointer table sUnk_08506B38 (cvaos), 3 languages x
964 entries. English = ids 0..963. Read by the game through GetString(id)
(sub_08041434).

Translation unit
  * dialogue strings are split into pages at 0x05 (wait-for-button); each page
    gets its own row, key "S0012.p03". Leading page control codes (speaker,
    portrait, box open/close) are kept out of the text and reported in the
    speaker/ctrl columns.
  * every other string is one row, key "S0348".
  * 0x06 (line break) is dropped from the translatable text: the overlay
    re-wraps Chinese to the box width. Inline codes that must survive
    translation are written as tokens: {btn:XX} button glyph, {sub} inserted
    string, {XX} any other control byte.

The overlay derives exactly the same keys from the ROM at runtime, so this
script and the C++ side must stay in sync (see SplitPages / Tokenize).

Usage: extract_text.py <USA rom> <out.tsv> [--merge existing.tsv]
"""
import csv
import struct
import sys

TABLE = 0x506B38
EN_COUNT = 964
ROM_SHA1 = "abd71fe01ebb201bcc133074db1dd8c5253776c7"

# (first id, last id, category, batch)
CATEGORIES = [
    (0, 10, "speaker", 1),
    (11, 90, "dialogue", 1),
    (91, 226, "item_name", 1),
    (227, 347, "soul_name", 1),
    (348, 483, "item_desc", 1),
    (484, 604, "soul_desc", 1),
    (605, 717, "enemy_name", 2),
    (718, 831, "enemy_desc", 2),
    (832, 841, "money", 0),      # "$400" etc. -- left as is
    (842, 914, "menu", 1),
    (915, 963, "place_music", 1),
]

BUTTON_BYTES = {0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12}   # button glyphs (d-pad, A, B, L, R, ...)
TWO_BYTE = {0x02, 0x03, 0x07}                   # control code followed by one argument byte


def category(i):
    for lo, hi, name, batch in CATEGORIES:
        if lo <= i <= hi:
            return name, batch
    return "other", 1


def read_string(rom, ptr):
    """Bytes after the 2-byte header, up to (not including) the 0x0A terminator."""
    body = ptr + 2
    end = rom.index(b"\n", body)
    return rom[body:end]


def tokenize(raw):
    """Translatable text of one page/string: drop 0x06, tokenise the rest."""
    out = []
    i = 0
    while i < len(raw):
        c = raw[i]
        if c == 0x06:
            if out and out[-1] != " ":
                out.append(" ")
        elif c == 0x09:
            pass  # page indent
        elif c == 0x13:
            out.append("{sub}")
        elif c in BUTTON_BYTES:
            out.append("{btn:%02X}" % c)
        elif c in TWO_BYTE and i + 1 < len(raw):
            out.append("{%02X:%02X}" % (c, raw[i + 1]))
            i += 1
        elif 0x20 <= c < 0x7F:
            out.append(chr(c))
        else:
            out.append("{%02X}" % c)
        i += 1
    return "".join(out).strip()


def split_pages(raw):
    """Split a dialogue string at 0x05. Returns [(speaker_arg, portrait_arg, page_bytes)].
    Leading 0x04 (close box), 0x09 (indent), 0x03 n (speaker), 0x07 n (portrait),
    0x02 n (effect) of each page are consumed as page controls."""
    pages = []
    speaker = portrait = None
    # Split at 0x05 *as a code*: argument bytes of 0x02/0x03/0x07 may be 0x05.
    chunks, cur, i = [], bytearray(), 0
    while i < len(raw):
        c = raw[i]
        if c in TWO_BYTE and i + 1 < len(raw):
            cur += raw[i:i + 2]
            i += 2
            continue
        if c == 0x05:
            chunks.append(bytes(cur))
            cur = bytearray()
        else:
            cur.append(c)
        i += 1
    chunks.append(bytes(cur))
    for chunk in chunks:
        i = 0
        while i < len(chunk):
            c = chunk[i]
            if c in (0x04, 0x09, 0x06):
                i += 1
            elif c == 0x03 and i + 1 < len(chunk):
                speaker = chunk[i + 1]
                i += 2
            elif c == 0x07 and i + 1 < len(chunk):
                portrait = chunk[i + 1]
                i += 2
            elif c == 0x02 and i + 1 < len(chunk):
                i += 2
            else:
                break
        body = chunk[i:]
        if tokenize(body):
            pages.append((speaker, portrait, body))
    return pages


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    rom = open(sys.argv[1], "rb").read()
    import hashlib
    if hashlib.sha1(rom).hexdigest() != ROM_SHA1:
        sys.exit("not the USA v1.0 ROM")
    merge = {}
    if "--merge" in sys.argv:
        with open(sys.argv[sys.argv.index("--merge") + 1], encoding="utf-8-sig", newline="") as f:
            for row in csv.DictReader(f, delimiter="\t"):
                merge[row["key"]] = row

    ptrs = [struct.unpack_from("<I", rom, TABLE + 4 * i)[0] - 0x08000000 for i in range(EN_COUNT)]
    names = [tokenize(read_string(rom, ptrs[i])) for i in range(11)]

    rows = []
    for i, p in enumerate(ptrs):
        raw = read_string(rom, p)
        cat, batch = category(i)
        if not tokenize(raw):
            continue
        if cat == "dialogue":
            for n, (spk, por, body) in enumerate(split_pages(raw), 1):
                who = names[spk + 1] if spk is not None and spk + 1 < len(names) else ""
                rows.append({"key": "S%04d.p%02d" % (i, n), "category": cat, "batch": batch,
                             "speaker": who, "en": tokenize(body), "zh": "", "note": ""})
        else:
            rows.append({"key": "S%04d" % i, "category": cat, "batch": batch,
                         "speaker": "", "en": tokenize(raw), "zh": "", "note": ""})

    for r in rows:
        old = merge.get(r["key"])
        if old:
            r["zh"] = old.get("zh", "")
            r["note"] = old.get("note", "")
            if old.get("en") and old["en"] != r["en"]:
                r["note"] = ("[EN CHANGED] " + r["note"]).strip()

    fields = ["key", "category", "batch", "speaker", "en", "zh", "note"]
    # utf-8-sig so Excel opens Chinese correctly
    with open(sys.argv[2], "w", encoding="utf-8-sig", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields, delimiter="\t", lineterminator="\r\n")
        w.writeheader()
        w.writerows(rows)

    from collections import Counter
    c = Counter(r["category"] for r in rows)
    chars = Counter()
    for r in rows:
        chars[r["category"]] += len(r["en"])
    print("rows:", len(rows))
    for k in c:
        print("  %-12s %4d rows %6d chars" % (k, c[k], chars[k]))


if __name__ == "__main__":
    main()
