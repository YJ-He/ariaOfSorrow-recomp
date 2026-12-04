#!/usr/bin/env python3
"""Export the shippable translation table.

The working table (assets/translation/zh_CN.tsv, local only) carries the
game's English text and reference translations for proofreading. The overlay
only needs each string's key and its Chinese text, so the committed table
(localization/zh_CN.tsv) keeps just those two columns: no game text.

usage: export_translation.py [working tsv] [out tsv]
"""
import csv, os, sys

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, 'assets', 'translation', 'zh_CN.tsv')
dst = sys.argv[2] if len(sys.argv) > 2 else os.path.join(root, 'localization', 'zh_CN.tsv')

rows = list(csv.reader(open(src, encoding='utf-8-sig', newline=''), delimiter='\t'))
hdr = [h.strip() for h in rows[0]]
k, z = hdr.index('key'), hdr.index('zh')
out = [(r[k].strip(), r[z].strip()) for r in rows[1:] if len(r) > z and r[z].strip()]
os.makedirs(os.path.dirname(dst), exist_ok=True)
with open(dst, 'w', encoding='utf-8', newline='\n') as f:
    f.write('key\tzh\n')
    for key, zh in out:
        f.write('%s\t%s\n' % (key, zh.replace('\t', ' ').replace('\n', ' ')))
print('wrote %d translations to %s' % (len(out), dst))
