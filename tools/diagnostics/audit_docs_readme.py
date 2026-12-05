"""audit_docs_readme.py -- report structural damage in docs/README.md.

Context: an earlier reordering pass (fix_docs_index_order.py) treated the
file as if it contained ONE numbered table, but it actually contains TWO
(the main document list and a merge-mapping table). Rows were permuted
across both. This script reports what the file looks like now so the damage
can be assessed precisely instead of guessed at.

Usage:
    python tools/diagnostics/audit_docs_readme.py [--dump N]
"""

import io
import os
import re
import sys

PATH = os.path.join(r"C:\Users\wang\Desktop\R3nzSkin", "docs", "README.md")
LINK_ROW = re.compile(r"^\| `(\d{2})-")


def wcwidth_safe(s: str) -> str:
    """Console is GBK on this machine; drop chars it cannot encode."""
    out = []
    for ch in s:
        try:
            ch.encode("gbk")
            out.append(ch)
        except UnicodeEncodeError:
            out.append("?")
    return "".join(out)


def main(argv):
    dump = 0
    if "--dump" in argv:
        i = argv.index("--dump")
        if i + 1 < len(argv):
            dump = int(argv[i + 1])

    lines = io.open(PATH, encoding="utf-8-sig").read().splitlines()

    print(f"total lines: {len(lines)}")

    # Locate every table block (consecutive lines starting with '|').
    blocks = []
    cur = None
    for i, line in enumerate(lines):
        if line.startswith("|"):
            if cur is None:
                cur = {"start": i, "rows": []}
            cur["rows"].append((i, line))
        else:
            if cur is not None:
                blocks.append(cur)
                cur = None
    if cur is not None:
        blocks.append(cur)

    print(f"table blocks: {len(blocks)}")
    for b in blocks:
        nums = []
        for _, line in b["rows"]:
            m = LINK_ROW.match(line)
            if m:
                nums.append(int(m.group(1)))
        header = wcwidth_safe(b["rows"][0][1][:80]) if b["rows"] else ""
        print(f"  block @line {b['start'] + 1:4d}  rows={len(b['rows']):3d}  nums={nums}")
        print(f"    header: {header}")

    if dump:
        print(f"\n--- first {dump} lines ---")
        for i, line in enumerate(lines[:dump], 1):
            print(f"{i:4d}| {wcwidth_safe(line[:110])}")

    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
