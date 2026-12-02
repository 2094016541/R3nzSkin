#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
pe_probe.py —— 只读 PE 结构探针，用于回答 Q3（国服 exe 是否被加壳）

只做分析，不修改任何文件。输出：
  - 机器类型、节区数量、节区名、每节 raw/virtual 大小、熵值
  - IMAGE_BASE
  - 是否出现 ACE 特征节名（.ace 等）

判定加壳的经验规则（写死在代码里，不猜测）：
  - 若绝大多数节区名为 .ace，或主代码节熵 >= 7.9，判为"疑似加壳，静态提码不可行"
  - 否则判为"普通 PE，可静态分析"

用法：
  python pe_probe.py <exe路径>
  python pe_probe.py <exe路径> --json
"""

from __future__ import annotations

import argparse
import json
import math
import struct
import sys
from collections import Counter


def entropy(data: bytes) -> float:
    if not data:
        return 0.0
    counts = Counter(data)
    total = len(data)
    result = 0.0
    for count in counts.values():
        p = count / total
        result -= p * math.log2(p)
    return result


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def analyze(path: str) -> dict:
    with open(path, "rb") as f:
        buf = f.read()

    out = {
        "path": path,
        "file_size": len(buf),
        "is_pe": False,
        "errors": [],
    }

    if len(buf) < 0x40 or buf[0:2] != b"MZ":
        out["errors"].append("不是 MZ 头")
        return out

    e_lfanew = u32(buf, 0x3C)
    if e_lfanew == 0 or e_lfanew + 0x18 >= len(buf):
        out["errors"].append(f"e_lfanew 越界: 0x{e_lfanew:X}")
        return out
    if buf[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        out["errors"].append("缺少 PE 签名")
        return out

    out["is_pe"] = True
    file_hdr = e_lfanew + 4
    machine = u16(buf, file_hdr)
    num_sections = u16(buf, file_hdr + 2)
    opt_size = u16(buf, file_hdr + 16)
    characteristics = u16(buf, file_hdr + 18)

    out["machine"] = f"0x{machine:04X}"
    out["machine_name"] = {0x8664: "x64", 0x14C: "x86", 0xAA64: "ARM64"}.get(machine, "unknown")
    out["characteristics"] = f"0x{characteristics:04X}"
    out["is_dll"] = bool(characteristics & 0x2000)
    out["num_sections"] = num_sections

    opt = file_hdr + 20
    magic = u16(buf, opt) if opt + 2 <= len(buf) else 0
    out["optional_magic"] = f"0x{magic:04X}"
    out["pe32_plus"] = (magic == 0x20B)

    if magic == 0x20B and opt + 0x18 + 8 <= len(buf):
        out["image_base"] = f"0x{u32(buf, opt + 0x18) | (u32(buf, opt + 0x1C) << 32):X}"
        out["size_of_image"] = f"0x{u32(buf, opt + 0x38):X}"
    elif magic == 0x10B:
        out["image_base"] = f"0x{u32(buf, opt + 0x1C):X}"
        out["size_of_image"] = f"0x{u32(buf, opt + 0x38):X}"

    sections = []
    sec = opt + opt_size
    for i in range(num_sections):
        base = sec + i * 40
        if base + 40 > len(buf):
            out["errors"].append(f"节区表越界于第 {i} 项")
            break
        raw_name = buf[base:base + 8]
        name = raw_name.split(b"\x00", 1)[0].decode("latin-1", errors="replace")
        vsize = u32(buf, base + 8)
        vaddr = u32(buf, base + 12)
        raw_size = u32(buf, base + 16)
        raw_ptr = u32(buf, base + 20)
        chars = u32(buf, base + 36)

        body = buf[raw_ptr:raw_ptr + raw_size] if raw_ptr and raw_size and raw_ptr + raw_size <= len(buf) else b""
        ent = entropy(body) if body else 0.0

        sections.append({
            "name": name,
            "virtual_size": f"0x{vsize:X}",
            "virtual_address": f"0x{vaddr:X}",
            "raw_size": f"0x{raw_size:X}",
            "raw_ptr": f"0x{raw_ptr:X}",
            "characteristics": f"0x{chars:08X}",
            "executable": bool(chars & 0x20000000),
            "entropy": round(ent, 4),
            "entropy_source": "raw" if body else "none",
        })

    out["sections"] = sections

    # ---- 加壳判定（规则固定，不臆测）----
    names = [s["name"] for s in sections]
    ace_count = sum(1 for n in names if n.lower().startswith(".ace"))
    out["ace_section_count"] = ace_count
    out["section_name_histogram"] = dict(Counter(names))

    exec_secs = [s for s in sections if s["executable"] and s["entropy_source"] == "raw"]
    max_exec_entropy = max((s["entropy"] for s in exec_secs), default=0.0)
    out["max_executable_entropy"] = max_exec_entropy

    reasons = []
    packed = False
    if ace_count > 0 and ace_count >= max(1, num_sections - 1):
        packed = True
        reasons.append(f"{ace_count}/{num_sections} 个节区名为 .ace*")
    if max_exec_entropy >= 7.9:
        packed = True
        reasons.append(f"可执行节区最大熵 {max_exec_entropy} >= 7.9")

    out["verdict"] = "PACKED_LIKELY" if packed else "PLAINTEXT_PE"
    out["verdict_reasons"] = reasons
    out["static_signature_extraction"] = (
        "不可行，需运行时内存 dump" if packed else "可行，可从磁盘静态提取"
    )
    return out


def render(a: dict) -> str:
    lines = []
    lines.append(f"文件: {a['path']}")
    lines.append(f"大小: {a['file_size']} 字节")
    if a.get("errors"):
        for e in a["errors"]:
            lines.append(f"  [错误] {e}")
    if not a.get("is_pe"):
        lines.append("结论: 非 PE 或解析失败")
        return "\n".join(lines)

    lines.append(f"架构: {a['machine_name']} ({a['machine']})   类型: {'DLL' if a['is_dll'] else 'EXE'}")
    lines.append(f"PE32+: {a['pe32_plus']}")
    if "image_base" in a:
        lines.append(f"ImageBase: {a['image_base']}   SizeOfImage: {a.get('size_of_image')}")
    lines.append(f"节区数: {a['num_sections']}")
    lines.append("")
    lines.append(f"{'名称':<10}{'VSize':>12}{'RawSize':>12}{'熵':>8}  {'X':<2}")
    for s in a["sections"]:
        x = "X" if s["executable"] else ""
        lines.append(f"{s['name']:<10}{s['virtual_size']:>12}{s['raw_size']:>12}{s['entropy']:>8.4f}  {x:<2}")
    lines.append("")
    lines.append(f"节名直方图: {a['section_name_histogram']}")
    lines.append(f".ace 节区数: {a['ace_section_count']}")
    lines.append(f"可执行节区最大熵: {a['max_executable_entropy']}")
    lines.append("")
    lines.append(f"判定: {a['verdict']}")
    for r in a["verdict_reasons"]:
        lines.append(f"  依据: {r}")
    lines.append(f"静态提码: {a['static_signature_extraction']}")
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("path")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    try:
        a = analyze(args.path)
    except OSError as e:
        print(f"读取失败: {e}")
        return 2

    if args.json:
        print(json.dumps(a, ensure_ascii=False, indent=2))
    else:
        print(render(a))

    return 0 if a.get("is_pe") else 1


if __name__ == "__main__":
    sys.exit(main())
