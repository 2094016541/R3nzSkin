"""register_doc.py -- append one row to the docs/README.md index table.

The index's first table lists every `NN-name.md`. Adding a document without
registering it here makes it invisible to a future reader, so this is the
mechanical step that keeps the index honest.

Idempotent: if the marker string is already present it does nothing.

USAGE
    python tools/diagnostics/register_doc.py --marker "17-参考工具逆向" \
        --row "<full markdown table row>" [--apply]
"""

import io
import os
import re
import sys

INDEX = os.path.join(r"C:\Users\wang\Desktop\R3nzSkin", "docs", "README.md")
NUM_ROW = re.compile(r"^\| `(\d{2}) -|^\| `(\d{2})-")


def main(argv):
    marker = row = None
    apply_fix = "--apply" in argv
    for i, a in enumerate(argv):
        if a == "--marker" and i + 1 < len(argv):
            marker = argv[i + 1]
        if a == "--row" and i + 1 < len(argv):
            row = argv[i + 1]

    if not marker or not row:
        print("usage: register_doc.py --marker <text> --row <table row> [--apply]")
        return 1

    src = io.open(INDEX, encoding="utf-8-sig").read()
    if marker in src:
        print(f"already registered: {marker}")
        return 0

    lines = src.splitlines(keepends=True)

    # Insert right after the highest-numbered doc row we can find.
    last_num, last_pos = -1, None
    for i, line in enumerate(lines):
        m = re.match(r"^\| `(\d{2})-", line)
        if m:
            n = int(m.group(1))
            if n > last_num:
                last_num, last_pos = n, i

    if last_pos is None:
        print("ERROR: no document rows found in index")
        return 2

    if not row.endswith("\n"):
        row += "\n"

    lines.insert(last_pos + 1, row)
    out = "".join(lines)

    if not apply_fix:
        print(f"would insert after NN={last_num} (line {last_pos + 1})")
        print("(dry run -- pass --apply to write)")
        return 0

    io.open(INDEX, "w", encoding="utf-8-sig", newline="\r\n").write(out)
    print(f"registered after NN={last_num}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
