"""wad_zstd_scan.py -- recover zstd payloads from a WAD without parsing its TOC.

WHY THIS APPROACH
    The CN client's WAD headers are not laid out per the public v3 spec: after
    the "RW" 03 04 magic the bytes are high-entropy, so toc_offset/entry_size/
    count read as garbage (we got count = 2,908,936,151). Reverse-engineering
    that variant is unbounded work.

    But the *payloads* inside are ordinary zstd frames, which start with the
    magic 28 B5 2F FD. So we can locate every frame by magic, decompress it,
    and inspect the plaintext -- no container parsing required.

    This is enough for our goal: the zh_CN localization WAD contains the
    localized skin and chroma name strings, and we only need to read them.

USAGE
    python tools/datamine/wad_zstd_scan.py \
        --wad "<zh_CN-assets.wad>" \
        [--min-len 2] [--out artifacts/wad_strings.json]
"""

import json
import os
import re
import struct
import sys

try:
    from compression import zstd
except ImportError:
    print("ERROR: needs Python 3.14+ (compression.zstd)")
    raise SystemExit(2)

ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"

# A CJK run of 2+ chars, or an ASCII word of 3+ chars.
CJK_RUN = re.compile(
    "(?:[\u4e00-\u9fff\uff08\uff09\u3001\uff0c\uff1a\u00b7"
    "\uff01\uff1f\u2018\u2019\u201c\u201d\uff1b]{2,})"
)
ASCII_WORD = re.compile(r"[A-Za-z][A-Za-z0-9_]{2,}")


def enc_ok(ch):
    try:
        ch.encode("gbk")
        return True
    except UnicodeEncodeError:
        return False


def sp(*a, **k):
    print(*["".join(c if enc_ok(c) else "?" for c in str(x)) for x in a], **k)


def find_frames(data):
    """Yield (offset, decompressed_bytes) for every zstd frame that decodes."""
    pos = 0
    n = len(data)
    while True:
        i = data.find(ZSTD_MAGIC, pos)
        if i < 0:
            return
        pos = i + 1
        # Try a generous window; zstd stops at its frame end.
        chunk = data[i:i + 8 * 1024 * 1024]
        try:
            out = zstd.decompress(chunk)
        except Exception:
            continue
        if out:
            yield i, out


def main(argv):
    wad = out = None
    for i, a in enumerate(argv):
        if a == "--wad" and i + 1 < len(argv):
            wad = argv[i + 1]
        elif a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]

    if not wad or not os.path.exists(wad):
        sp(f"ERROR: --wad not found: {wad}")
        return 2

    data = open(wad, "rb").read()
    sp(f"wad  : {os.path.basename(wad)}")
    sp(f"size : {len(data):,} bytes")

    frames = 0
    total_out = 0
    cjk_strings = {}
    ascii_strings = {}

    for off, blob in find_frames(data):
        frames += 1
        total_out += len(blob)
        try:
            text = blob.decode("utf-8")
        except UnicodeDecodeError:
            continue

        for m in CJK_RUN.finditer(text):
            s = m.group()
            if len(s) >= 2:
                cjk_strings[s] = cjk_strings.get(s, 0) + 1
        for m in ASCII_WORD.finditer(text):
            s = m.group()
            ascii_strings[s] = ascii_strings.get(s, 0) + 1

        if frames % 200 == 0:
            sp(f"  ... {frames} frames, {total_out/1024/1024:.1f} MB out, "
               f"{len(cjk_strings)} distinct CJK")

    sp("")
    sp(f"zstd frames decoded : {frames:,}")
    sp(f"decompressed total  : {total_out/1024/1024:.1f} MB")
    sp(f"distinct CJK strings: {len(cjk_strings):,}")
    sp(f"distinct ASCII words: {len(ascii_strings):,}")

    # Chroma names in these files are typically "<skin name> <colour>" or a
    # standalone colour word. Surface anything containing common chroma markers.
    markers = ("炫彩", "Chrom", "chrom", "至臻", "神话", "限定")
    hits = [s for s in cjk_strings if any(mk in s for mk in markers)]
    sp(f"\nstrings containing chroma markers: {len(hits)}")
    for s in hits[:40]:
        sp(f"  {s}")

    sp("\nsample of all CJK strings:")
    for s in list(cjk_strings)[:30]:
        sp(f"  {s}")

    if out:
        os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
        json.dump(
            {
                "source": wad,
                "frames": frames,
                "cjk": sorted(cjk_strings),
                "ascii": sorted(ascii_strings),
            },
            open(out, "w", encoding="utf-8"), ensure_ascii=False, indent=1,
        )
        sp(f"\nWROTE {out}")

    return 0 if frames else 3


if __name__ == "__main__":
    sys.exit(main(sys.argv))
