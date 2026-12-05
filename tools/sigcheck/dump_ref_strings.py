"""dump_ref_strings.py -- dump the printable string pool around a known hit.

WHY
    extract_ref_sigs.py found that the reference tool embeds
        "88 54 24 10 55 53 56 57 41 54 41 55 41 56 41"
    which is exactly our SIG_DATASTACK_UPDATE pattern (and it already resolves
    on the CN client). That means the tool carries a signature table very close
    to ours. The remaining CN-equivalents we need (SIG_PLAYER, SIG_HEROLIST,
    SIG_SKINID) are likely sitting in the same table a few hundred bytes away.

    This script dumps every printable ASCII string in a window around a given
    file offset, so the full table can be read in order.

USAGE
    python tools/sigcheck/dump_ref_strings.py <exe> <offset> [radius]
"""

import sys


def printable_runs(buf, minlen=4):
    """Yield (offset, text) for runs of printable bytes."""
    out = []
    start = None
    for i, b in enumerate(buf):
        ok = 32 <= b < 127
        if ok and start is None:
            start = i
        elif not ok and start is not None:
            if i - start >= minlen:
                out.append((start, buf[start:i].decode("ascii", "replace")))
            start = None
    if start is not None and len(buf) - start >= minlen:
        out.append((start, buf[start:].decode("ascii", "replace")))
    return out


def main(argv):
    if len(argv) < 3:
        print("usage: dump_ref_strings.py <exe> <offset> [radius]")
        return 1

    path = argv[1]
    center = int(argv[2], 0)
    radius = int(argv[3]) if len(argv) > 3 else 3000

    data = open(path, "rb").read()
    lo = max(0, center - radius)
    hi = min(len(data), center + radius)
    window = data[lo:hi]

    print(f"file   : {path}")
    print(f"window : 0x{lo:08X} .. 0x{hi:08X}  ({len(window)} bytes)")
    print()

    for off, text in printable_runs(window):
        abs_off = lo + off
        marker = "  <<< HIT" if abs(abs_off - center) < 4 else ""
        if len(text) > 160:
            text = text[:160] + "..."
        print(f"0x{abs_off:08X}  {text}{marker}")

    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
