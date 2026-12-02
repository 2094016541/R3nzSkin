#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
dll_import_probe.py —— 只读解析 DLL/EXE 的导入表，列出它用到的 Win32 API

用途：核实"某个二进制是用什么方式做注入的"，不靠猜测。
例如判断 cslol-dll-legacy.dll 是否真的用 SetWindowsHookEx。

用法：python dll_import_probe.py <pe文件> [--filter 关键字]
"""

import argparse
import struct
import sys


def sections(buf):
    e = struct.unpack_from("<I", buf, 0x3C)[0]
    fh = e + 4
    n = struct.unpack_from("<H", buf, fh + 2)[0]
    opt_size = struct.unpack_from("<H", buf, fh + 16)[0]
    base = fh + 20 + opt_size
    out = []
    for i in range(n):
        p = base + i * 40
        if p + 40 > len(buf):
            break
        name = buf[p:p + 8].split(b"\x00", 1)[0].decode("latin-1", "replace")
        vsize, vaddr, rsize, rptr = struct.unpack_from("<IIII", buf, p + 8)
        out.append({"name": name, "va": vaddr, "vsize": vsize,
                    "raw_ptr": rptr, "raw_size": rsize})
    return out


def rva_to_off(secs, rva):
    for s in secs:
        if s["va"] <= rva < s["va"] + max(s["vsize"], s["raw_size"]):
            delta = rva - s["va"]
            if delta < s["raw_size"]:
                return s["raw_ptr"] + delta
    return None


def read_cstr(buf, off):
    if off is None or off >= len(buf):
        return None
    end = buf.find(b"\x00", off)
    if end == -1:
        return None
    try:
        return buf[off:end].decode("ascii")
    except UnicodeDecodeError:
        return None


def imports(buf):
    secs = sections(buf)
    e = struct.unpack_from("<I", buf, 0x3C)[0]
    fh = e + 4
    opt_size = struct.unpack_from("<H", buf, fh + 16)[0]
    opt = fh + 20
    magic = struct.unpack_from("<H", buf, opt)[0]
    is64 = (magic == 0x20B)

    # DataDirectory[1] = Import Table
    dd = opt + (112 if is64 else 96)
    imp_rva = struct.unpack_from("<I", buf, dd + 8)[0]
    if not imp_rva:
        return {}

    result = {}
    off = rva_to_off(secs, imp_rva)
    if off is None:
        return {}

    idx = 0
    while True:
        d = off + idx * 20
        if d + 20 > len(buf):
            break
        oft, _ts, _fwd, name_rva, ft = struct.unpack_from("<IIIII", buf, d)
        if name_rva == 0 and ft == 0:
            break
        dll = read_cstr(buf, rva_to_off(secs, name_rva))
        if dll:
            thunk_rva = oft or ft
            names = []
            t = rva_to_off(secs, thunk_rva)
            step = 8 if is64 else 4
            if t:
                j = 0
                while t + (j + 1) * step <= len(buf):
                    val = struct.unpack_from("<Q" if is64 else "<I", buf, t + j * step)[0]
                    if val == 0:
                        break
                    # 最高位为 1 表示按序号导入
                    if not (val >> (63 if is64 else 31)):
                        hiname = rva_to_off(secs, (val & 0x7FFFFFFF) + 2)
                        fn = read_cstr(buf, hiname)
                        if fn:
                            names.append(fn)
                    j += 1
            result[dll] = names
        idx += 1

    return result


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("path")
    ap.add_argument("--filter", default="")
    args = ap.parse_args()

    buf = open(args.path, "rb").read()
    if buf[0:2] != b"MZ":
        print("不是 PE 文件")
        return 2

    imp = imports(buf)
    total = sum(len(v) for v in imp.values())

    print(f"文件: {args.path}")
    print(f"导入 DLL 数: {len(imp)}   导入函数总数: {total}")
    print()

    key_apis = [
        "SetWindowsHookEx", "UnhookWindowsHookEx", "CallNextHookEx",
        "CreateRemoteThread", "NtCreateThreadEx", "RtlCreateUserThread",
        "VirtualAllocEx", "WriteProcessMemory", "ReadProcessMemory",
        "OpenProcess", "LoadLibrary", "GetProcAddress", "CreateFile",
        "QueueUserAPC", "SetThreadContext", "VirtualProtectEx",
    ]

    print("=== 注入相关 API 命中情况 ===")
    hits = {}
    for dll, names in imp.items():
        for fn in names:
            for k in key_apis:
                if fn.startswith(k) or k in fn:
                    hits.setdefault(k, []).append(f"{dll}!{fn}")
    for k in key_apis:
        got = hits.get(k)
        if got:
            print(f"  [YES] {k}")
            for g in sorted(set(got))[:4]:
                print(f"          {g}")
        else:
            print(f"  [ no] {k}")

    print()
    print("=== 全部导入（按 DLL）===")
    for dll in sorted(imp):
        names = imp[dll]
        if args.filter and args.filter.lower() not in dll.lower():
            continue
        print(f"\n[{dll}] ({len(names)})")
        for fn in sorted(names):
            if args.filter and args.filter.lower() not in fn.lower():
                continue
            print(f"  {fn}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
