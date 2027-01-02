"""Check docs/README.md for structural problems that keep recurring.

This file has been rewritten several times, and three times the result kept a
duplicated copy of the old sections at the bottom -- the doc then had two
"## 一、文档集结构" headings and two contradicting "一句话现状" blocks. Reading
it gave contradictory answers to "what is the current state", which is exactly
the failure mode this project cannot afford.

So: make it a check, not a habit of noticing.

Exit code 0 = clean, 1 = problems found.
"""
import re
import sys
from pathlib import Path

README = Path(r"C:\Users\wang\Desktop\R3nzSkin\docs\README.md")

text = README.read_text(encoding="utf-8")
lines = text.splitlines()

problems = []

# 1) No duplicated top-level headings. Each "## ..." should appear once.
seen = {}
for i, ln in enumerate(lines, 1):
    m = re.match(r"^##\s+(.+?)\s*$", ln)
    if not m:
        continue
    title = m.group(1)
    if title in seen:
        problems.append(
            f"duplicate H2 '{title}' at line {i} (first seen line {seen[title]})")
    else:
        seen[title] = i

# 2) Exactly one "一句话现状" section: two of them means stale content survived.
state = [t for t in seen if "一句话现状" in t]
if len(state) != 1:
    problems.append(f"expected exactly 1 '一句话现状' section, found {len(state)}")

# 3) Every numbered doc referenced with backticks must exist on disk.
referenced = set(re.findall(r"`(\d{2}-[^`]+\.md)`", text))
missing = [n for n in sorted(referenced) if not (README.parent / n).exists()]
for n in missing:
    problems.append(f"referenced but missing on disk: {n}")

# 4) Files on disk that nothing references -- warn only, not an error.
#    2027-01-02: only numbered docs (NN-*.md) are subject to the index rule;
#    release-notes / other non-numbered files are exempt.
on_disk = {p.name for p in README.parent.glob("*.md")} - {"README.md"}
numbered = {n for n in on_disk if re.match(r"^\d{2}-", n)}
unreferenced = sorted(numbered - referenced)
for n in unreferenced:
    problems.append(f"on disk but not indexed: {n}")

if problems:
    print("README structure problems:")
    for p in problems:
        print("  -", p)
    sys.exit(1)

print("docs/README.md OK")
print(f"  {len(seen)} H2 sections, {len(referenced)} referenced docs, all present")
