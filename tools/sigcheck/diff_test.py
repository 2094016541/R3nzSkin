#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
diff_test.py —— sigcheck 双实现差分测试（P1 的核心验证）

目的：证明 C++ 版与 Python 版行为一致，从而任一份的判定都可信。
若两者不一致，说明至少有一方有 bug，P4 的所有结论都不能用。

做法：
  对 N 个真实 PE × M 条特征码 × 4 种语义，分别运行两个实现，
  比对【命中数】与【解引用目标】两个关键量。

判据：
  - 全部 SAME → 通过
  - 任何 MISMATCH → 失败，样本存档待查

用法：
  python diff_test.py --cpp <sigcheck.exe> --py <sigcheck.py> --corpus <目录>
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys

PY = r"C:\Python314\python.exe"

# 覆盖：长码/短码/含通配/不含通配/带 E8 前缀/带 read 语义常见形态
PATTERNS = [
    ("wildcard-call", "E8 ? ? ? ? 90 90 90"),
    ("exact", "E8 10 00 00 00 90 90 90"),
    ("absent", "41 42 43 44 45 46 47 48"),
    ("call-bare", "E8 ? ? ? ?"),
    ("read-mov", "48 8B 0D ? ? ? ?"),
    ("read-mov2", "48 8B 05 ? ? ? ?"),
    ("relative-lea", "48 8D 8D ? ? 00 00"),
    ("stack-prolog", "48 83 EC 28"),
    ("push-rbp", "40 53 48 83 EC 20"),
    ("short", "CC CC CC"),
    ("long-prolog", "48 89 5C 24 08 48 89 74 24 10 57"),
    ("ret", "C3"),
]

SEMANTICS = ["none", "read", "relative", "call"]


def run_cpp(exe: str, dump: str, sig: str, sem: str):
    cmd = [exe, "--dump", dump, "--sig", sig, "--max", "64"]
    if sem != "none":
        cmd.append("--" + sem)
    try:
        p = subprocess.run(cmd, capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=120)
        return p.returncode, p.stdout
    except Exception as e:
        return -99, f"<exception {e}>"


def run_py(pyfile: str, dump: str, sig: str, sem: str):
    cmd = [PY, pyfile, "--dump", dump, "--sig", sig, "--max", "64"]
    if sem != "none":
        cmd.append("--" + sem)
    try:
        p = subprocess.run(cmd, capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=120)
        return p.returncode, p.stdout
    except Exception as e:
        return -99, f"<exception {e}>"


def parse(out: str):
    """从输出中提取 (hits, sorted targets, verdict)。"""
    hits = None
    m = re.search(r"命中数[：:]\s*(\d+)", out)
    if m:
        hits = int(m.group(1))

    targets = re.findall(r"target=0x([0-9A-Fa-f]+)", out)
    targets = sorted(int(t, 16) for t in targets)

    verdict = ""
    for line in out.splitlines():
        if line.startswith("判定："):
            verdict = line.split("：", 1)[1].strip()[:60]
    return hits, targets, verdict


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cpp", required=True)
    ap.add_argument("--py", required=True)
    ap.add_argument("--corpus", required=True)
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    files = []
    for name in sorted(os.listdir(args.corpus)):
        p = os.path.join(args.corpus, name)
        if os.path.isfile(p) and (name.lower().endswith(".dll") or name.lower().endswith(".exe")):
            files.append(p)
    if not files:
        print(f"语料目录没有 PE 文件: {args.corpus}")
        return 2

    total = 0
    same = 0
    mismatch = []
    detail = []

    for f in files:
        for pname, sig in PATTERNS:
            for sem in SEMANTICS:
                total += 1
                rc1, o1 = run_cpp(args.cpp, f, sig, sem)
                rc2, o2 = run_py(args.py, f, sig, sem)

                h1, t1, v1 = parse(o1)
                h2, t2, v2 = parse(o2)

                # 判据：命中数一致 + 目标列表一致 + 成功/失败倾向一致
                ok = (h1 == h2) and (t1 == t2) and ((rc1 == 0) == (rc2 == 0))

                rec = {
                    "file": os.path.basename(f),
                    "pattern": pname,
                    "semantics": sem,
                    "cpp": {"rc": rc1, "hits": h1, "targets": t1, "verdict": v1},
                    "py": {"rc": rc2, "hits": h2, "targets": t2, "verdict": v2},
                    "same": ok,
                }
                detail.append(rec)

                if ok:
                    same += 1
                else:
                    mismatch.append(rec)

    print(f"对比组合数: {total}")
    print(f"一致 (SAME): {same}")
    print(f"不一致 (MISMATCH): {len(mismatch)}")
    print()

    if mismatch:
        print("=== 前 8 条不一致 ===")
        for rec in mismatch[:8]:
            print(f"\n文件 {rec['file']}  码 {rec['pattern']}  语义 {rec['semantics']}")
            print(f"  C++ : rc={rec['cpp']['rc']} hits={rec['cpp']['hits']} "
                  f"targets={[hex(x) for x in rec['cpp']['targets'][:3]]}")
            print(f"  PY  : rc={rec['py']['rc']} hits={rec['py']['hits']} "
                  f"targets={[hex(x) for x in rec['py']['targets'][:3]]}")

    if args.out:
        with open(args.out, "w", encoding="utf-8") as fp:
            json.dump({"total": total, "same": same,
                       "mismatch_count": len(mismatch),
                       "mismatches": mismatch, "all": detail},
                      fp, ensure_ascii=False, indent=2)
        print(f"\n明细已写入 {args.out}")

    print()
    print("结果:", "PASS" if not mismatch else "FAIL")
    return 0 if not mismatch else 1


if __name__ == "__main__":
    sys.exit(main())
