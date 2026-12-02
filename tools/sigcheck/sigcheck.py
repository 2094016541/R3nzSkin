#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
sigcheck.py —— sigcheck.cpp 的 Python 等价实现（用于无 MSVC 环境下的即时校验）

为什么存在这份文件：
  sigcheck.cpp 需要 MSVC 编译；本机未安装 VS/SDK，无法编译。
  算法完全一致（同样的 '?' 通配解析、同样的 read/relative/call 三种解引用），
  所以可以先在这里跑通逻辑、验证判定规则，等装好 VS 再编 C++ 版。

用法：
  python sigcheck.py --selftest
  python sigcheck.py --dump <file> --sig "48 8B 0D ? ? ? ? 48 8B DA" [--read|--relative|--call]
                     [--data-only] [--max N] [--image-size 0x2A00000]

与 memory.cpp 对齐的关键点：
  - '?' 或 '??' 都折算为一个通配字节
  - read 语义：以 (命中 + 首个通配字节序号) 处取 8 字节指针
    （对应 *reinterpret_cast<std::uint8_t**>(address + pattern.find_first_of('?') / 3)）
  - relative 语义：target = hit + int32(hit+3) + 7
  - call 语义：hit[0] == 0xE8 时 target = hit + int32(hit+1) + 5
"""

from __future__ import annotations

import argparse
import struct
import sys
from dataclasses import dataclass, field
from typing import List


# ---------------------------------------------------------------- 解析

def parse_pattern(text: str) -> List[int]:
    """返回字节列表，-1 表示通配。语义与 memory.cpp::pattern_to_byte 一致。"""
    out: List[int] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if ch in " \t\r\n":
            i += 1
            continue
        if ch == "?":
            i += 1
            if i < n and text[i] == "?":
                i += 1
            out.append(-1)
            continue
        if ch not in "0123456789abcdefABCDEF":
            raise ValueError(f"非法字符 {ch!r} 位于偏移 {i}")
        # 最多两位十六进制
        j = i
        while j < n and j - i < 2 and text[j] in "0123456789abcdefABCDEF":
            j += 1
        out.append(int(text[i:j], 16))
        i = j
    if not out:
        raise ValueError("空特征码")
    return out


def first_wildcard_index(pat: List[int]) -> int:
    for idx, v in enumerate(pat):
        if v == -1:
            return idx
    return 0


# ---------------------------------------------------------------- PE 取段

def first_section_range(buf: bytes):
    """返回 (begin, length) 或 None。对应 memory.cpp 用 IMAGE_FIRST_SECTION + SizeOfRawData。"""
    if len(buf) < 0x40 or buf[0:2] != b"MZ":
        return None
    e_lfanew = struct.unpack_from("<I", buf, 0x3C)[0]
    if e_lfanew == 0 or e_lfanew + 0x18 >= len(buf):
        return None
    if buf[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        return None
    file_hdr = e_lfanew + 4
    num_sections = struct.unpack_from("<H", buf, file_hdr + 2)[0]
    opt_size = struct.unpack_from("<H", buf, file_hdr + 16)[0]
    sec = file_hdr + 20 + opt_size
    for _ in range(num_sections):
        if sec + 40 > len(buf):
            break
        size_raw = struct.unpack_from("<I", buf, sec + 16)[0]
        ptr_raw = struct.unpack_from("<I", buf, sec + 20)[0]
        if size_raw and ptr_raw and ptr_raw + size_raw <= len(buf):
            return (ptr_raw, size_raw)
        sec += 40
    return None


# ---------------------------------------------------------------- 扫描

@dataclass
class Hit:
    offset: int
    target: int = 0
    note: str = ""
    resolved: bool = False


def scan(buf: bytes, pat: List[int], begin: int, length: int,
         mode: str, wildcard_idx: int, max_hits: int) -> List[Hit]:
    hits: List[Hit] = []
    end = begin + length
    plen = len(pat)
    if plen == 0 or length < plen:
        return hits

    i = begin
    while i + plen <= end and i + plen <= len(buf):
        ok = True
        for j in range(plen):
            if pat[j] != -1 and buf[i + j] != pat[j]:
                ok = False
                break
        if ok:
            h = Hit(offset=i)
            if mode == "read":
                at = i + wildcard_idx
                if at + 8 <= len(buf):
                    h.target = struct.unpack_from("<Q", buf, at)[0]
                    h.resolved = True
                    h.note = "read"
            elif mode == "relative":
                if i + 7 <= len(buf):
                    rel = struct.unpack_from("<i", buf, i + 3)[0]
                    # 带符号运算：负偏移不能当成巨大正数
                    t = i + rel + 7
                    if t >= 0:
                        h.target = t
                        h.resolved = True
                        h.note = "relative"
                    else:
                        h.note = "relative(负偏移，落到文件起点之前)"
            elif mode == "call":
                if buf[i] == 0xE8 and i + 5 <= len(buf):
                    rel = struct.unpack_from("<i", buf, i + 1)[0]
                    t = i + rel + 5
                    if t >= 0:
                        h.target = t
                        h.resolved = True
                        h.note = "call"
                    else:
                        h.note = "call(负偏移)"
                else:
                    h.note = "非 E8，未解引用"
            hits.append(h)
            if len(hits) >= max_hits:
                break
        i += 1
    return hits


# ---------------------------------------------------------------- selftest

def selftest() -> int:
    failed = 0

    # 造一段假代码
    code = bytearray(b"\x90" * 64)
    code[0] = 0xE8
    struct.pack_into("<i", code, 1, 0x10)      # target = 0 + 0x10 + 5 = 0x15
    code[8] = 0xE8
    struct.pack_into("<i", code, 9, 0x20)      # target = 8 + 0x20 + 5 = 0x2D

    cases = [
        ("通配匹配", bytes(code), "E8 ? ? ? ? 90 90 90", 2),
        ("精确匹配", bytes(code), "E8 10 00 00 00 90 90 90", 1),
        ("不存在",   bytes(code), "41 42 43 44", 0),
    ]

    for name, data, pat_text, expect in cases:
        try:
            pat = parse_pattern(pat_text)
        except ValueError as e:
            print(f"[FAIL] {name}: 解析失败 {e}")
            failed += 1
            continue
        hits = scan(data, pat, 0, len(data), "none", first_wildcard_index(pat), 64)
        if len(hits) == expect:
            print(f"[ OK ] {name} -> hits={len(hits)}")
        else:
            print(f"[FAIL] {name} -> 期望 {expect} 实际 {len(hits)}")
            failed += 1

    # call 语义
    pat = parse_pattern("E8 ? ? ? ?")
    hits = scan(bytes(code), pat, 0, len(code), "call", first_wildcard_index(pat), 64)
    if len(hits) == 2 and hits[0].target == 0x15 and hits[1].target == 0x2D:
        print(f"[ OK ] call 语义 -> targets=0x{hits[0].target:X}, 0x{hits[1].target:X}")
    else:
        got = [f"0x{h.target:X}" for h in hits]
        print(f"[FAIL] call 语义 -> 期望 0x15, 0x2D 实际 {got}")
        failed += 1

    # 唯一性判定：同一条码命中两处但解引用到同一目标（模拟"码不够长"的反例）
    code2 = bytearray(b"\x90" * 128)
    for pos in (0, 64):
        code2[pos] = 0xE8
        struct.pack_into("<i", code2, pos + 1, 0x100 - pos - 5)  # 都指向 0x100
    hits = scan(bytes(code2), pat, 0, len(code2), "call", first_wildcard_index(pat), 64)
    targets = {h.target for h in hits if h.resolved}
    if len(hits) == 2 and targets == {0x100}:
        print(f"[ OK ] 多命中同目标 -> 判定为可用（hits=2, target=0x100）")
    else:
        print(f"[FAIL] 多命中同目标 -> hits={len(hits)} targets={targets}")
        failed += 1

    # 多命中不同目标 -> 应判定为不可用
    code3 = bytearray(b"\x90" * 128)
    for pos, rel in ((0, 0x10), (64, 0x40)):
        code3[pos] = 0xE8
        struct.pack_into("<i", code3, pos + 1, rel)
    hits = scan(bytes(code3), pat, 0, len(code3), "call", first_wildcard_index(pat), 64)
    targets = {h.target for h in hits if h.resolved}
    if len(targets) == 2:
        print(f"[ OK ] 多命中多目标 -> 判定为不可用（需加长码）")
    else:
        print(f"[FAIL] 多命中多目标 -> targets={targets}")
        failed += 1

    # 命中但解引用失败（语义选错）-> 不得判为可用。这是"假 PASS"回归用例。
    # 特征码首字节不是 E8，用 --call 语义必然解不出目标。
    code4 = b"\x48\x83\xEC\x28\xE8\x11\x22\x33\x44" + b"\x90" * 32
    pat4 = parse_pattern("48 83 EC 28 E8")
    hits4 = scan(code4, pat4, 0, len(code4), "call", first_wildcard_index(pat4), 64)
    if len(hits4) == 1 and not hits4[0].resolved:
        print("[ OK ] 命中但解不出 -> 不会误判为可用（hits=1, resolved=False）")
    else:
        print(f"[FAIL] 命中但解不出 -> hits={len(hits4)} resolved={[h.resolved for h in hits4]}")
        failed += 1

    # --read 语义在同样输入上应能解出目标（换语义即可用）
    hits5 = scan(code4, pat4, 0, len(code4), "read", 0, 64)
    if len(hits5) == 1 and hits5[0].resolved:
        print(f"[ OK ] 换用 --read 语义后成功解出 target=0x{hits5[0].target:X}")
    else:
        print(f"[FAIL] --read 语义未解出 -> resolved={[h.resolved for h in hits5]}")
        failed += 1

    print()
    print("selftest:", "PASS" if failed == 0 else "FAIL")
    return 0 if failed == 0 else 1


# ---------------------------------------------------------------- main

def main() -> int:
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--dump")
    ap.add_argument("--sig")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--read", action="store_true")
    mode.add_argument("--relative", action="store_true")
    mode.add_argument("--call", action="store_true")
    ap.add_argument("--data-only", action="store_true")
    ap.add_argument("--image-size", type=lambda s: int(s, 16), default=0)
    ap.add_argument("--max", type=int, default=64)
    ap.add_argument("--ctx", type=int, default=16)
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if not args.dump or not args.sig:
        ap.print_usage()
        return 2

    m = "read" if args.read else "relative" if args.relative else "call" if args.call else "none"

    try:
        pat = parse_pattern(args.sig)
    except ValueError as e:
        print(f"特征码解析失败：{e}")
        return 2

    with open(args.dump, "rb") as f:
        buf = f.read()

    begin, length = 0, len(buf)
    if args.data_only:
        r = first_section_range(buf)
        if r:
            begin, length = r
            print(f"扫描范围：第一个节区 file+0x{begin:X} 长度 0x{length:X}")
        else:
            print("扫描范围：输入非合法 PE，退回全文件扫描")
    else:
        print(f"扫描范围：全文件，长度 0x{length:X}")

    widx = first_wildcard_index(pat)
    hits = scan(buf, pat, begin, length, m, widx, args.max)

    print(f"\n特征码：{args.sig}")
    print(f"通配符首位置（字节序号）：{widx}")
    print(f"语义：{m}")
    print(f"命中数：{len(hits)}\n")

    if not hits:
        print("判定：hits=0 —— 该码在本 dump 中不存在。国服/外服 build 不同时这是最常见结果，")
        print("      需从本 dump 重新提取，不要沿用另一侧的码。")
        return 1

    for idx, h in enumerate(hits):
        ctx = min(args.ctx, len(buf) - h.offset)
        raw = " ".join(f"{b:02X}" for b in buf[h.offset:h.offset + ctx])
        print(f"[{idx:3d}] file+0x{h.offset:08X}  {raw}")
        if h.resolved:
            warn = ""
            if args.image_size and h.target >= args.image_size:
                warn = f"  [超出 image-size 0x{args.image_size:X}，可疑]"
            print(f"      -> target=0x{h.target:X} ({h.note}){warn}")
        elif h.note.startswith("非 E8"):
            print(f"      -> 未解引用：该命中首字节不是 0xE8，call 语义不适用")
            print(f"         这不是码错，是语义选错。若目标是函数起点就用 --call，")
            print(f"         若是数据引用就用 --read / --relative。")
        elif h.note:
            print(f"      -> 未解引用：{h.note}")

    targets = [h.target for h in hits if h.resolved and h.target]
    print()

    # 判定必须以"解引用是否成功"为前提。命中但没解出来，不能算通过：
    # 那正是本工具要消灭的"第一个命中恰好对"式运气。
    if not targets:
        if m == "none":
            print(f"判定：{len(hits)} 处命中，但未指定语义，无法确认目标。")
            print("      请补 --read / --relative / --call 之一后再判定是否可用。")
        else:
            print(f"判定：{len(hits)} 处命中，但按 --{m} 语义解引用失败 —— 不可用。")
            print("      码匹配到了，却解不出落在镜像内的目标，说明语义选错或码不完整。")
        return 1

    if len(set(targets)) == 1 and len(targets) == len(hits):
        print(f"判定：全部命中解引用到同一目标 0x{targets[0]:X} —— 码足够唯一，可用。")
    elif len(set(targets)) == 1:
        print(f"判定：{len(targets)}/{len(hits)} 处命中解引用到同一目标 0x{targets[0]:X}。")
        print("      其余命中未解出，需逐一确认它们是不是同一函数的另一段。")
    else:
        print(f"判定：命中指向 {len(set(targets))} 个不同目标 —— 码不够唯一，需加长尾部字节后重测。")
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
