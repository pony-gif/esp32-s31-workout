"""校验 ui_strings.h 里每个非 ASCII 字符都在 ui_font_cjk20.c 的字库里。"""
import os
import re

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
STRH = os.path.join(ROOT, 'ui', 'ui_strings.h')
FONTC = os.path.join(ROOT, 'ui', 'ui_font_cjk20.c')

src = open(STRH, encoding='utf-8').read()
chars = sorted(set(ch for ch in src if ord(ch) > 0x7F), key=ord)

fontc = open(FONTC, encoding='utf-8').read()
m = re.search(r'unicode_list_0\[\]\s*=\s*\{(.*?)\};', fontc, re.S)
vals = set(int(x, 16) + 32 for x in re.findall(r'0x([0-9a-fA-F]{4})', m.group(1)))

missing = [ch for ch in chars if ord(ch) not in vals]
print('chars in ui_strings.h : %d' % len(chars))
print('glyphs in font        : %d' % len(vals))
print('missing               : %d' % len(missing))
for ch in missing:
    print('  U+%04X  %s' % (ord(ch), ch))