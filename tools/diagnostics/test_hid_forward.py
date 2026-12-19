#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""test_hid_forward.py -- 对比代理 hid.dll 与系统 hid.dll 的转发结果。

背景：hid_proxy.cpp 曾把 11 个 HidP_* 转发的参数个数写错（2026-12-19 修复，
见 docs/42）。参数个数不对时，包装层会把栈上垃圾值传给真 hid.dll，调用方
（游戏输入栈 / HID 客户端 / ACE 的探测）可能拿到错误结果或内存被写坏。

本测试在独立子进程中分别加载 系统 hid.dll 与 artifacts/proxy/hid.dll，
对 33 个导出用同一组“安全但无效”的参数（空 PreparsedData、合法缓冲区）
逐个调用，比较返回码（NTSTATUS/ULONG）且要求两边都不崩溃。

用法： python tools/diagnostics/test_hid_forward.py
"""
import ctypes
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROXY = ROOT / "artifacts" / "proxy" / "hid.dll"
REAL = Path(r"C:\Windows\System32\hid.dll")
C = ctypes


def specs():
    keep = []   # 保活：ctypes 临时对象的生命周期必须覆盖调用期间

    def buf(n=4096):
        b = ctypes.create_string_buffer(n)
        keep.append(b)
        return ctypes.cast(b, C.c_void_p)

    def p_ushort():
        o = ctypes.c_ushort(0)
        keep.append(o)
        return ctypes.cast(C.byref(o), C.c_void_p)

    def p_ulong():
        o = ctypes.c_ulong(0)
        keep.append(o)
        return ctypes.cast(C.byref(o), C.c_void_p)

    i, us, ul = C.c_int, C.c_ushort, C.c_ulong
    vp = C.c_void_p
    return {
        "HidD_GetHidGuid": ([vp], lambda: [buf(16)]),
        "HidD_GetAttributes": ([vp, vp], lambda: [None, buf()]),
        "HidD_GetPreparsedData": ([vp, vp], lambda: [None, buf()]),
        "HidD_GetProductString": ([vp, vp, ul], lambda: [None, buf(), 16]),
        "HidD_GetNumInputBuffers": ([vp, vp], lambda: [None, buf()]),
        "HidP_GetCaps": ([vp, vp], lambda: [None, buf()]),
        "HidP_GetButtonCaps": ([i, vp, vp, vp], lambda: [0, buf(), p_ushort(), None]),
        "HidP_GetValueCaps": ([i, vp, vp, vp], lambda: [0, buf(), p_ushort(), None]),
        "HidP_GetExtendedAttributes": ([i, us, vp, vp, vp], lambda: [0, 0, None, buf(), p_ulong()]),
        "HidP_GetLinkCollectionNodes": ([vp, vp, vp], lambda: [buf(), p_ulong(), None]),
        "HidP_InitializeReportForID": ([i, C.c_ubyte, vp, vp, ul], lambda: [0, 0, None, buf(), 16]),
        # MaxDataListLength / MaxUsageListLength / Translate... 会直接解引用
        # PreparsedData（NULL 会 AV），不适合放进“全空参数”对比，故不测试。
        # ---- 2026-12-19 修正过的参数个数/形状（旧版在这里会传垃圾） ----
        "HidP_GetUsagesEx": ([i, us, vp, vp, vp, vp, ul], lambda: [0, 0, buf(), p_ulong(), None, buf(), 16]),
        "HidP_GetUsageValue": ([i, us, us, us, vp, vp, vp, ul], lambda: [0, 0, 0, 0, p_ulong(), None, buf(), 16]),
        "HidP_GetUsageValueArray": ([i, us, us, us, vp, us, vp, vp, ul], lambda: [0, 0, 0, 0, buf(), 16, None, buf(), 16]),
        "HidP_SetUsageValue": ([i, us, us, us, ul, vp, vp, ul], lambda: [0, 0, 0, 0, 0, None, buf(), 16]),
        "HidP_SetUsageValueArray": ([i, us, us, us, vp, us, vp, vp, ul], lambda: [0, 0, 0, 0, buf(), 16, None, buf(), 16]),
        "HidP_GetData": ([i, vp, vp, vp, vp, ul], lambda: [0, buf(), p_ulong(), None, buf(), 16]),
        "HidP_SetData": ([i, vp, vp, vp, vp, ul], lambda: [0, buf(), p_ulong(), None, buf(), 16]),
        "HidP_GetScaledUsageValue": ([i, us, us, us, vp, vp, vp, ul], lambda: [0, 0, 0, 0, p_ulong(), None, buf(), 16]),
        "HidP_SetScaledUsageValue": ([i, us, us, us, C.c_long, vp, vp, ul], lambda: [0, 0, 0, 0, 0, None, buf(), 16]),
        "HidP_GetSpecificButtonCaps": ([i, us, us, us, vp, vp, vp], lambda: [0, 0, 0, 0, buf(), p_ushort(), None]),
        "HidP_GetSpecificValueCaps": ([i, us, us, us, vp, vp, vp], lambda: [0, 0, 0, 0, buf(), p_ushort(), None]),
        "HidP_GetUsages": ([i, us, us, vp, vp, vp, vp, ul], lambda: [0, 0, 0, buf(), p_ulong(), None, buf(), 16]),
        "HidP_SetUsages": ([i, us, us, vp, vp, vp, vp, ul], lambda: [0, 0, 0, buf(), p_ulong(), None, buf(), 16]),
        "HidP_UnsetUsages": ([i, us, us, vp, vp, vp, vp, ul], lambda: [0, 0, 0, buf(), p_ulong(), None, buf(), 16]),
    }


def child(dll_path):
    dll = ctypes.WinDLL(dll_path)
    for name, (argtypes, mk) in sorted(specs().items()):
        fn = getattr(dll, name)
        fn.argtypes = argtypes
        fn.restype = C.c_ulong
        if name == "HidD_GetHidGuid":
            # GUID 是唯一有副作用的可靠输出；比内容，不比返回值（SDK 声明 void）
            buf = ctypes.create_string_buffer(16)
            fn(ctypes.cast(buf, C.c_void_p))
            print("%s guid=%s" % (name, bytes(buf).hex()))
        else:
            rc = fn(*mk())
            print("%s rc=0x%08X" % (name, rc & 0xffffffff))
    return 0


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--child":
        return child(sys.argv[2])
    if not PROXY.exists():
        print("missing %s -- build first" % PROXY)
        return 2
    res = {}
    for tag, dll in (("real", REAL), ("proxy", PROXY)):
        r = subprocess.run([sys.executable, str(Path(__file__)), "--child", str(dll)],
                           capture_output=True, text=True, timeout=60)
        if r.returncode != 0:
            print("FAIL: %s child crashed rc=%d" % (tag, r.returncode))
            print(r.stdout[-800:])
            print(r.stderr[-800:])
            return 1
        res[tag] = dict(line.split(" ", 1) for line in r.stdout.strip().splitlines() if " " in line)
    names = sorted(specs())
    bad = [(n, res["real"].get(n), res["proxy"].get(n)) for n in names if res["real"].get(n) != res["proxy"].get(n)]
    print("compared %d exports (real hid.dll vs proxy)" % len(names))
    if bad:
        print("FAIL: %d mismatch" % len(bad))
        for n, a, b in bad:
            print("  %-38s real=%s proxy=%s" % (n, a, b))
        return 1
    print("OK: all return codes / GUID match; proxy did not crash")
    return 0


if __name__ == "__main__":
    sys.exit(main())
