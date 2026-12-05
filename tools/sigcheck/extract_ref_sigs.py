"""extract_ref_sigs.py -- mine signature patterns and offsets from a PE binary.

PURPOSE
    The reference tool (LOL动态特效换肤16.23.exe) demonstrably changes skins on
    the same CN client build we target. We do not have its source, but the
    signature byte patterns it searches for are almost certainly present as
    string/byte data in its image, and those patterns ARE the CN equivalents we
    could not find for SIG_PLAYER / SIG_HEROLIST / SIG_SKINID.

WHAT THIS LOOKS FOR
    1. ASCII signature strings, the common forms used by skin tools:
           "48 8B 05 ? ? ? ? 4C 8B"
           "48 8B 05 ?? ?? ?? ?? 4C 8B"
           "488B05????????4C8B"     (no separators)
    2. Lone hex-ish tokens near the word "sig"/"pattern"/"offset"
    3. UTF-16LE variants of the same

    It prints every hit with its file offset so a follow-up pass can map the
    offset back to a section and, if useful, disassemble around it.

USAGE
    python tools/sigcheck/extract_ref_sigs.py "<path to exe>"
"""

import re
import sys

# "48 8B 05 ? ? ? ? 4C 8B"  /  "48 8B 05 ?? ?? ?? ??"
SEP_PATTERN = re.compile(
    rb"(?:[0-9A-Fa-f]{2}[ ?]{1,2}){4,}(?:[0-9A-Fa-f]{2})"
)

# "488B05????????4C8B"  -- no separators, wildcards as ?? or **
NOSEP_PATTERN = re.compile(rb"[0-9A-Fa-f?*]{24,}")

# Words that indicate an offset/config table rather than a code signature
KW = re.compile(rb"(?i)(signature|sig|pattern|offset|GameClient|HeroList|SkinId)")


def is_hexish(blob: bytes) -> bool:
    """True when the token is mostly hex digits and wildcards."""
    good = sum(1 for c in blob if c in b"0123456789abcdefABCDEF?* ")
    return good >= len(blob) * 0.9


def main(argv):
    if len(argv) < 2:
        print("usage: extract_ref_sigs.py <pe-file>")
        return 1

    path = argv[1]
    data = open(path, "rb").read()
    print(f"file: {path}  size: {len(data)}")

    hits = []

    # --- separated form, ascii ---
    for m in SEP_PATTERN.finditer(data):
        blob = m.group()
        if not is_hexish(blob):
            continue
        # Require at least one wildcard OR >=6 bytes; random hex runs in binary
        # code are extremely common, wildcards are not.
        nbytes = len(re.findall(rb"[0-9A-Fa-f]{2}", blob))
        if b"?" not in blob and nbytes < 8:
            continue
        if nbytes < 4:
            continue
        hits.append((m.start(), "ascii-sep", blob))

    # --- no-separator form ---
    for m in NOSEP_PATTERN.finditer(data):
        blob = m.group()
        if not is_hexish(blob):
            continue
        if b"?" not in blob and b"*" not in blob:
            continue
        if len(blob) < 24:
            continue
        hits.append((m.start(), "ascii-nosep", blob))

    # --- utf16le variants of separated form ---
    u16 = data.decode("latin-1")
    for m in re.finditer(r"(?:[0-9A-Fa-f]{2}[ ?]{1,2}){5,}(?:[0-9A-Fa-f]{2})", u16):
        seg = m.group()
        if "?" in seg or len(seg) >= 30:
            hits.append((m.start(), "utf16-ish", seg.encode("latin-1", "ignore")))

    print(f"raw candidate hits: {len(hits)}")

    # Keep only tokens whose surrounding 200 bytes look like config/table data
    strong = []
    for off, kind, blob in hits:
        lo = max(0, off - 200)
        hi = min(len(data), off + 260)
        ctx = data[lo:hi]
        if KW.search(ctx):
            strong.append((off, kind, blob, True))
        else:
            strong.append((off, kind, blob, False))

    strong.sort(key=lambda t: (not t[3], t[0]))

    print(f"\n--- top hits (keyword-context first) ---")
    shown = 0
    for off, kind, blob, kw in strong:
        if shown >= 120:
            break
        try:
            txt = blob.decode("ascii", "replace")
        except Exception:
            txt = repr(blob)
        if len(txt) > 100:
            txt = txt[:100] + "..."
        print(f"  0x{off:08X}  {kind:11s} {'KW ' if kw else '   '} {txt}")
        shown += 1

    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
