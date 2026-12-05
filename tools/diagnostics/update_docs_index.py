"""update_docs_index.py -- register new documents in docs/README.md.

The index table is the single entry point for docs/. New documents must be
listed there or they become invisible to future readers.

Idempotent: rerunning after a successful apply reports "already present".

Run:  python tools/diagnostics/update_docs_index.py [--apply]
"""

import io
import os
import re
import sys

REPO = r"C:\Users\wang\Desktop\R3nzSkin"
INDEX = os.path.join(REPO, "docs", "README.md")

# (marker used to detect presence, row text)
ROWS = [
    (
        "13-真机验证清单-2026-12-05",
        "| `13-真机验证清单-2026-12-05.md` | 2026-12-05 轮次真机判据表："
        "v3.2 虚表改写验证步骤、五项设计缺陷与修法、GUI.cpp 编码损坏与恢复的复盘、硬性约束 | 2026-12-05 |\n",
    ),
    (
        "14-国服特征码-形状兜底方案",
        "| `14-国服特征码-形状兜底方案.md` | 完整特征码在国服为何必然失效、"
        "按形状搜索 + 结构排序的兜底方案、跨对局指针比对的定论方法 | 2026-12-05 |\n",
    ),
    (
        "15-首次真机对局实测-2026-12-05",
        "| `15-首次真机对局实测-2026-12-05.md` | **首次真实对局扫描数据**："
        "15 条特征码逐条命中表（8 命中 / 7 未命中）、localPlayer 为空的根因、"
        "候选排序与下一步最小代价路径 | 2026-12-05 |\n",
    ),
    (
        "16-代码审查与加固记录-2026-12-05",
        "| `16-代码审查与加固记录-2026-12-05.md` | 全面检查轮："
        "4 个真实缺陷（uninstall 空指针 / Logger 数据竞争 / init 过早返回 / "
        "心跳半初始化）、性能隐患收紧、判定不改的项及理由、清理清单 | 2026-12-05 |\n",
    ),
]

ANCHOR_PREFIX = "| `11-"


def main(argv):
    apply = "--apply" in argv

    if not os.path.exists(INDEX):
        print(f"ERROR: {INDEX} not found")
        return 2

    src = io.open(INDEX, encoding="utf-8-sig").read()

    missing = [(marker, row) for marker, row in ROWS if marker not in src]
    if not missing:
        print("all documents already registered; nothing to do")
        return 0

    lines = src.splitlines(keepends=True)

    insert_at = None
    for i, line in enumerate(lines):
        if line.startswith(ANCHOR_PREFIX):
            insert_at = i + 1
    if insert_at is None:
        print("ERROR: anchor row (11-) not found in index table")
        return 2

    block = "".join(row for _, row in missing)
    lines.insert(insert_at, block)
    out = "".join(lines)

    count = len(re.findall(r"^\| `\d{2}-", out, re.M))
    print(f"registering {len(missing)} document(s); table rows now {count}")

    if not apply:
        print("(dry run -- pass --apply to write)")
        return 0

    io.open(INDEX, "w", encoding="utf-8-sig", newline="\r\n").write(out)
    print("WROTE", INDEX)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
