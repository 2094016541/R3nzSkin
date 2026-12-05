"""repair_docs_readme.py -- separate and reorder the two interleaved tables.

WHAT WENT WRONG
    fix_docs_index_order.py assumed docs/README.md held ONE numbered table and
    sorted every line matching  ^\\| `NN-
    It actually holds TWO, and both kinds of row start with "| `NN-":
        table A  "文档集结构"  文件 | 职责 | 合并自            -> 3 cells
        table B  "合并映射表"  原文件 | 并入 | 章节前缀 | 说明 -> 4 cells
    Rows from both were permuted together and are now interleaved.

WHY NOTHING IS LOST
    The pass only permuted existing lines; it never deleted any. Line count is
    still 183 and every original row is still present exactly once. So the
    repair only has to (a) split by cell count and (b) re-sort each group.

REPAIR (mechanical, no memory of the old order required)
    1. Walk the whole file, collect every row whose first cell is `NN-name.md`
       together with its cell count.
    2. Group: 3 cells -> table A, 4 cells -> table B.
    3. Sort each group by NN (stable, so ties keep file order).
    4. Re-emit: table A block, then table B block, keeping all non-row lines
       (headings, prose, separators, the "**28 -> 9**" summary, the trailing
       tables) attached to their sections in order.

    Section anchors are the "## " headings, so nothing depends on line numbers.

USAGE
    python tools/diagnostics/repair_docs_readme.py            # dry run
    python tools/diagnostics/repair_docs_readme.py --apply    # write
"""

import io
import os
import re
import sys

PATH = os.path.join(r"C:\Users\wang\Desktop\R3nzSkin", "docs", "README.md")
NUM_ROW = re.compile(r"^\| `(\d{2})-")


def cell_count(line: str) -> int:
    s = line.strip()
    if not s.startswith("|"):
        return 0
    return len(s.strip("|").split("|"))


def main(argv):
    apply = "--apply" in argv

    raw = io.open(PATH, encoding="utf-8-sig").read()
    lines = raw.splitlines(keepends=True)

    # Locate section boundaries by heading text, not by index.
    idx_a = idx_b = None
    for i, line in enumerate(lines):
        if line.startswith("## ") and "文档集结构" in line:
            idx_a = i
        if line.startswith("## ") and "合并映射" in line:
            idx_b = i
    if idx_a is None or idx_b is None or idx_b <= idx_a:
        print(f"ERROR: section headings not found (A={idx_a}, B={idx_b})")
        return 2

    print(f"section A heading at line {idx_a + 1}")
    print(f"section B heading at line {idx_b + 1}")

    # Everything before section A stays untouched.
    head = lines[:idx_a]

    # Split the rest into: A section, B section, tail.
    a_span = lines[idx_a:idx_b]

    tail_start = None
    for i in range(idx_b + 1, len(lines)):
        if lines[i].startswith("## "):
            tail_start = i
            break
    if tail_start is None:
        tail_start = len(lines)
    b_span = lines[idx_b:tail_start]
    tail = lines[tail_start:]

    def split_span(span, tag):
        """Return (non_row_lines, {cols: [(num, line), ...]})."""
        non_row, by_cols = [], {}
        for line in span:
            m = NUM_ROW.match(line)
            if not m:
                non_row.append(line)
                continue
            n = cell_count(line)
            by_cols.setdefault(n, []).append((int(m.group(1)), line))
        for n, rows in by_cols.items():
            print(f"  [{tag}] {n}-cell rows: {len(rows)} nums={[x for x, _ in rows]}")
        return non_row, by_cols

    a_non, a_cols = split_span(a_span, "A-span")
    b_non, b_cols = split_span(b_span, "B-span")

    # Merge the 4-cell rows found in A's span into table B.
    table_a = a_cols.get(3, [])
    table_b = b_cols.get(4, []) + a_cols.get(4, [])

    # 3-cell rows found inside B's span belong to table A.
    table_a += b_cols.get(3, [])

    # Deduplicate exact-duplicate lines (the permute step could not create
    # duplicates, but be defensive), then stable-sort by number.
    def dedup(rows):
        seen, out = set(), []
        for num, line in rows:
            if line in seen:
                print(f"  NOTE: dropping duplicate row (num {num})")
                continue
            seen.add(line)
            out.append((num, line))
        return out

    table_a = sorted(dedup(table_a), key=lambda t: t[0])
    table_b = sorted(dedup(table_b), key=lambda t: t[0])

    print(f"\ntable A rows: {len(table_a)}  nums={[n for n, _ in table_a]}")
    print(f"table B rows: {len(table_b)}  nums={[n for n, _ in table_b]}")
    print(f"expected    : A=11 (01..11), B=28 (the original merge mapping)")

    if not apply:
        print("\n(dry run -- pass --apply to write)")
        return 0

    # Rebuild each section: keep its heading + separator (up to first row),
    # then the sorted rows, then any remaining non-row lines from that span.
    def rebuild(span, rows, non_row):
        first_row = None
        for i, line in enumerate(span):
            if NUM_ROW.match(line):
                first_row = i
                break
        if first_row is None:
            return span
        pre = span[:first_row]
        # Non-row lines that appear AFTER the first row (blank lines, summary,
        # etc.) must be preserved in their relative order.
        post = [l for l in non_row if l not in pre]
        return pre + [line for _, line in rows] + post

    out_a = rebuild(a_span, table_a, a_non)
    out_b = rebuild(b_span, table_b, b_non)

    io.open(PATH, "w", encoding="utf-8-sig", newline="\r\n").write(
        "".join(head + out_a + out_b + tail)
    )
    print(f"\nWROTE {PATH}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
