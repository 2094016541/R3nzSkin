"""fix_docs_index_order.py -- keep the docs index table in numeric order.

The index is a markdown table whose first column is `| `NN-name.md` |`.
This script re-sorts only those rows by NN, leaving every other line
(prose, other tables, separators) exactly where it is.

Run:  python tools/diagnostics/fix_docs_index_order.py [--apply]
"""

import io
import os
import re
import sys

REPO = r"C:\Users\wang\Desktop\R3nzSkin"
INDEX = os.path.join(REPO, "docs", "README.md")

ROW_RE = re.compile(r"^\| `(\d{2})-")


def main(argv):
    apply = "--apply" in argv

    src = io.open(INDEX, encoding="utf-8-sig").read()
    lines = src.splitlines(keepends=True)

    positions = []
    rows = []
    for i, line in enumerate(lines):
        m = ROW_RE.match(line)
        if m:
            positions.append(i)
            rows.append((int(m.group(1)), line))

    if not positions:
        print("ERROR: no index rows found")
        return 2

    before = [n for n, _ in rows]
    ordered = sorted(rows, key=lambda t: t[0])
    after = [n for n, _ in ordered]

    print(f"rows found: {len(rows)}")
    print(f"before: {before}")
    print(f"after : {after}")

    if before == after:
        print("already in order; nothing to do")
        return 0

    # Only these slots get rewritten; everything else is untouched.
    for pos, (_, line) in zip(positions, ordered):
        lines[pos] = line

    if not apply:
        print("(dry run -- pass --apply to write)")
        return 0

    io.open(INDEX, "w", encoding="utf-8-sig", newline="\r\n").write("".join(lines))
    print("WROTE", INDEX)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
