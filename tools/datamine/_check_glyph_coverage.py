"""One-off check: does the skin table contain characters outside the
ImGui "Chinese Simplified Common" 2500-char set?

The real-machine bug was 「黑帮狂花」 rendering as 「？？狂花」. That means
「帮」 has no glyph. This script counts how many distinct codepoints the skin
names use, so the fix (collect every codepoint from the table at font-init
time) can be stated in numbers rather than "should be fine".
"""
import re
import sys

PATH = r"C:\Users\wang\Desktop\R3nzSkin\R3nzSkin\SkinTable.gen.hpp"

src = open(PATH, encoding="utf-8").read()

row_re = re.compile(
    r'\{\s*"([^"]*)"\s*,\s*"([^"]*)"\s*,\s*(-?\d+)\s*,\s*"([^"]*)"')
rows = row_re.findall(src)

chars = set()
for champion_key, champion_name, skin_id, skin_name in rows:
    chars |= set(skin_name)
    chars |= set(champion_name)

nonascii = sorted(c for c in chars if ord(c) > 127)

print("rows parsed          :", len(rows))
print("distinct chars total :", len(chars))
print("non-ascii codepoints :", len(nonascii))
print("max codepoint        : U+%04X" % max(ord(c) for c in nonascii))
print("beyond BMP (U+FFFF)  :", sum(1 for c in nonascii if ord(c) > 0xFFFF))
print()
print("「帮」 present        :", "帮" in chars)

# ImGui's AddFontFromFileTTF glyph budget: one glyph = 1 ImWchar index, and the
# atlas is capped at 4096x4096 by default. At 15px a CJK glyph is ~15x15 plus
# padding, so roughly 25k glyphs fit -- well above what the table needs.
print()
print("sample of the first 80 non-ascii chars used:")
print("".join(nonascii[:80]))
