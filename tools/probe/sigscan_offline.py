#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
sigscan_offline.py —— 对 PE 文件做离线特征码扫描，用于 LoL 更新后的失效面判定。

为什么需要它：
  游戏进程受 ACE 内核保护，外部读内存被拒（0xC0000022），
  进程内扫描只能靠注入后写 %TEMP%\\r3nz_sig.log。
  而"这条特征码在新版 exe 里还存不存在"这个问题，
  完全可以对磁盘上的 PE 文件静态回答 —— 不需要注入、不需要管理员、不需要游戏在跑。

扫描范围与 R3nzSkin/memory.cpp::find_signature_all 保持一致：
  只扫 Characteristics 含 IMAGE_SCN_MEM_EXECUTE 或 IMAGE_SCN_CNT_CODE 的节，
  节长度取 max(VirtualSize, SizeOfRawData)，但受 raw 数据上限约束
  （磁盘文件里没有 zero-fill 部分，用 raw 长度才是安全上界）。

用法：
  python sigscan_offline.py --file "D:\\...\\League of Legends.exe"
  python sigscan_offline.py --file ... --json out.json
"""

from __future__ import annotations

import argparse
import json
import struct
import sys


# ---------------------------------------------------------------- PE 解析

def parse_pe(data: bytes):
    if data[:2] != b"MZ":
        raise ValueError("不是 MZ 文件")
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        raise ValueError("缺少 PE 签名")

    coff = e_lfanew + 4
    num_sections = struct.unpack_from("<H", data, coff + 2)[0]
    opt_size = struct.unpack_from("<H", data, coff + 16)[0]

    opt = coff + 20
    magic = struct.unpack_from("<H", data, opt)[0]
    is_pe32_plus = (magic == 0x20B)
    image_base = struct.unpack_from("<Q" if is_pe32_plus else "<I", data, opt + 24)[0]

    sec_off = opt + opt_size
    sections = []
    for i in range(num_sections):
        base = sec_off + i * 40
        name = data[base:base + 8].rstrip(b"\0").decode("ascii", "replace")
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, base + 8)
        chars = struct.unpack_from("<I", data, base + 36)[0]
        sections.append({
            "name": name, "vsize": vsize, "vaddr": vaddr,
            "rawsize": rawsize, "rawptr": rawptr, "chars": chars,
        })
    return {"image_base": image_base, "sections": sections}


def code_sections(data: bytes, pe):
    """与 find_signature_all 相同门槛：可执行或含代码。"""
    out = []
    for s in pe["sections"]:
        IMAGE_SCN_MEM_EXECUTE = 0x20000000
        IMAGE_SCN_CNT_CODE = 0x00000020
        if not (s["chars"] & IMAGE_SCN_MEM_EXECUTE or s["chars"] & IMAGE_SCN_CNT_CODE):
            continue
        start = s["rawptr"]
        # 磁盘文件只有 raw 字节；用 rawsize 作安全上界
        end = min(start + s["rawsize"], len(data))
        if end > start:
            out.append((s, data[start:end]))
    return out


# ---------------------------------------------------------------- 特征码

def parse_pattern(text: str):
    """'48 8B ? ?' -> [0x48, 0x8B, -1, -1]；与 memory.cpp::pattern_to_byte 等价。"""
    out = []
    i, n = 0, len(text)
    while i < n:
        ch = text[i]
        if ch in " \t\r\n":
            i += 1
            continue
        if ch == "?":
            out.append(-1)
            i += 1
            while i < n and text[i] == "?":
                i += 1
            continue
        out.append(int(text[i:i + 2], 16))
        i += 2
    return out


def scan(buf: bytes, pat):
    """返回全部命中偏移；上限 64 条，与 memory.cpp 一致。"""
    s = len(pat)
    if s == 0 or len(buf) < s:
        return []
    first = pat[0]
    hits = []
    # 以首字节做快速定位
    pos = 0
    while True:
        if first != -1:
            idx = buf.find(bytes([first]), pos)
            if idx < 0 or idx > len(buf) - s:
                break
        else:
            idx = pos
            if idx > len(buf) - s:
                break
        ok = True
        for j in range(s):
            d = pat[j]
            if d != -1 and buf[idx + j] != d:
                ok = False
                break
        if ok:
            hits.append(idx)
            if len(hits) >= 64:
                return hits
        pos = idx + 1
    return hits


# 从 Memory.hpp 抄下来的 14 条（顺序与文件一致）。
# 注意：全部是外服码，国服码在源码里标注为 [SIG_*_CN] 待补充。
SIGNATURES = [
    ("SIG_GAMECLIENT",      "gameClient", "48 8B 05 ? ? ? ? 4C 8B FA 83 78 0C 02", False),
    ("SIG_PLAYER",          "runtime",    "48 8B 3D ? ? ? ? 48 3B CF", False),
    ("SIG_HEROLIST",        "runtime",    "48 8B 05 ? ? ? ? 48 8B 78 08 8B 40 10 4C 8D 3C C7 49 3B FF", False),
    ("SIG_CHAMPIONMGR",     "runtime",    "48 8B 0D ? ? ? ? 48 69 D0 ? ? 00 00 48 8B 05", False),
    ("SIG_MINIONLIST",      "runtime",    "48 8B 0D ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? 48 8B C8 48 8B 10", True),
    ("SIG_TURRETLIST",      "runtime",    "48 8B 1D ? ? ? ? 48 8B 5B 28 48 85 DB", True),
    ("SIG_G_WINDOW",        "runtime",    "48 8B 0D ? ? ? ? FF 15 ? ? ? ? 48 8B 05 ? ? ? ?", False),
    ("SIG_CHARDATASTACK",   "runtime",    "48 8D 8D ? ? 00 00 44 8B 8C 24 ? ? 00 00", False),
    ("SIG_SKINID",          "runtime",    "40 38 BB ? ? 00 00 0F 85 ? ? 00 00 66 C7 83 ? ? ? ? ? ? 0F 31 48 C1 E2 20 4C 8D 83 ? ? 00 00 48 0B C2 44 8B CF 48 89 44 24 38 8B D7", False),
    ("SIG_SWAPCHAIN",       "runtime",    "48 8D BB ? ? ? ? C6 83 ? ? ? ? ? 0F 84", False),
    ("SIG_DATASTACK_PUSH",  "runtime",    "E8 ? ? ? ? 48 8D 8D ? ? 00 00 E8 ? ? ? ? 48 85 C0 74 ? 48 85 ED", False),
    ("SIG_DATASTACK_UPDATE","runtime",    "88 54 24 10 53 55 56 57 41 54 41 55 41 56 41", False),
    ("SIG_MATREGISTRY",     "runtime",    "E8 ? ? ? ? 8B 57 44", False),
    ("SIG_TRANSLATESTR",    "runtime",    "E8 ? ? ? ? 0F 57 DB 4C 8B C0 F3 0F 5A DE", True),
    ("SIG_GOLDREDIRECT",    "runtime",    "E8 ? ? ? ? 4C 3B F8 0F 94 C0", True),
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--file", required=True)
    ap.add_argument("--json")
    args = ap.parse_args()

    with open(args.file, "rb") as f:
        data = f.read()

    pe = parse_pe(data)
    secs = code_sections(data, pe)

    print(f"文件: {args.file}")
    print(f"大小: {len(data)} 字节, ImageBase: 0x{pe['image_base']:X}")
    print("扫描的节:")
    for s, buf in secs:
        print(f"  {s['name']:<10} vaddr=0x{s['vaddr']:08X} rawsize={s['rawsize']:<9} 字节")
    print()

    results = []
    missing_required = 0
    missing_optional = 0

    for name, scope, pat_text, optional in SIGNATURES:
        pat = parse_pattern(pat_text)
        total = []
        for s, buf in secs:
            for off in scan(buf, pat):
                total.append((s["name"], s["vaddr"] + off))
        status = "HIT" if total else "MISS"
        if not total:
            if optional:
                missing_optional += 1
            else:
                missing_required += 1
        locs = ", ".join(f"{n}+0x{o - pe['sections'][0]['vaddr']:X}" if False else f"{n}:0x{o:X}"
                         for n, o in total[:3])
        print(f"[{status}] {name:<22} optional={int(optional)} hits={len(total)}"
              + (f"  {locs}" if total else ""))
        results.append({
            "name": name, "optional": optional, "hits": len(total),
            "locations": [{"section": n, "rva": o - pe["image_base"] if o >= pe["image_base"] else o}
                          for n, o in total],
        })

    print()
    print(f"必填缺失: {missing_required}  可选缺失: {missing_optional}")
    print("整体: " + ("COMPLETE" if missing_required == 0 else "INCOMPLETE"))

    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump({
                "file": args.file,
                "image_base": pe["image_base"],
                "missing_required": missing_required,
                "missing_optional": missing_optional,
                "complete": missing_required == 0,
                "results": results,
            }, f, ensure_ascii=False, indent=2)
        print(f"JSON 已写入 {args.json}")

    return 0 if missing_required == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
