#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
nt_probe.py —— 测试原生 ntdll 调用是否被拦（只读）

背景：diag_lol.py 显示
  - OpenProcess 全部成功（含 ALL_ACCESS）
  - ProtectionLevel = None（不是 PPL）
  - 但 ReadProcessMemory / EnumProcessModulesEx 全部 Win32=5

这说明拦截发生在【用户态 API 层】（很可能是 ACE 对 kernel32/psapi 的 hook），
而不是内核保护级别。

本工具对比三条路径：
  A) kernel32!ReadProcessMemory          （已被证明失败）
  B) ntdll!NtReadVirtualMemory           （原生调用，绕过 kernel32）
  C) ntdll!NtQueryVirtualMemory          （查地址空间布局）

若 B 成功而 A 失败 → 拦截在用户态，原生调用可绕过 → 可以 dump
若 B 也失败         → 拦截在内核，外部读取确实不可行 → 只能走注入路线

用法：
  python nt_probe.py            （自动找游戏，需管理员）
"""

from __future__ import annotations

import ctypes
import ctypes.wintypes as wt
import os
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll")   # 不用 use_last_error，NTSTATUS 直接返回

PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
MEM_COMMIT = 0x1000

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.ReadProcessMemory.restype = wt.BOOL
k32.ReadProcessMemory.argtypes = [
    wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
]

ntdll.NtReadVirtualMemory.restype = ctypes.c_long
ntdll.NtReadVirtualMemory.argtypes = [
    wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
]
ntdll.NtQueryVirtualMemory.restype = ctypes.c_long
ntdll.NtQueryVirtualMemory.argtypes = [
    wt.HANDLE, ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
]

STATUS_SUCCESS = 0
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value


def is_admin() -> bool:
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def find_pid(name: str):
    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [
            ("dwSize", wt.DWORD), ("cntUsage", wt.DWORD),
            ("th32ProcessID", wt.DWORD),
            ("th32DefaultHeapID", ctypes.POINTER(ctypes.c_ulong)),
            ("th32ModuleID", wt.DWORD), ("cntThreads", wt.DWORD),
            ("th32ParentProcessID", wt.DWORD),
            ("pcPriClassBase", ctypes.c_long), ("dwFlags", wt.DWORD),
            ("szExeFile", wt.WCHAR * 260),
        ]

    k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
    k32.CreateToolhelp32Snapshot.argtypes = [wt.DWORD, wt.DWORD]
    k32.Process32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    k32.Process32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]

    snap = k32.CreateToolhelp32Snapshot(0x2, 0)
    if not snap or snap == INVALID_HANDLE_VALUE:
        return []
    e = PROCESSENTRY32W()
    e.dwSize = ctypes.sizeof(PROCESSENTRY32W)
    out = []
    ok = k32.Process32FirstW(snap, ctypes.byref(e))
    while ok:
        if e.szExeFile.lower() == name.lower():
            out.append(e.th32ProcessID)
        ok = k32.Process32NextW(snap, ctypes.byref(e))
    k32.CloseHandle(snap)
    return out


def main() -> int:
    lines = []

    def log(s=""):
        print(s)
        lines.append(s)

    if not is_admin():
        log("需要管理员权限。请右键 PowerShell -> 以管理员身份运行后重试。")
        return 6

    pids = find_pid("League of Legends.exe")
    if not pids:
        log("未找到 League of Legends.exe，请先进入对局。")
        return 5

    pid = pids[0]
    log(f"管理员: 是    目标 PID: {pid}")
    log("")

    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        log(f"OpenProcess 失败 Win32={ctypes.get_last_error()}")
        return 3
    log(f"OpenProcess 句柄: 0x{h: X}")

    # 先用 NtQueryVirtualMemory 查一块地址的信息，验证句柄本身可用
    log("")
    log("[1] NtQueryVirtualMemory（验证句柄有效性）")
    MEMORY_BASIC_INFORMATION64 = type(
        "MEMORY_BASIC_INFORMATION64",
        (ctypes.Structure,),
        {"_fields_": [
            ("BaseAddress", ctypes.c_ulonglong),
            ("AllocationBase", ctypes.c_ulonglong),
            ("AllocationProtect", wt.DWORD),
            ("__alignment1", wt.DWORD),
            ("RegionSize", ctypes.c_ulonglong),
            ("State", wt.DWORD),
            ("Protect", wt.DWORD),
            ("Type", wt.DWORD),
            ("__alignment2", wt.DWORD),
        ]},
    )
    mbi = MEMORY_BASIC_INFORMATION64()
    ret_len = ctypes.c_size_t(0)
    st = ntdll.NtQueryVirtualMemory(
        h, ctypes.c_void_p(0x7FFE0000), 0,
        ctypes.byref(mbi), ctypes.sizeof(mbi), ctypes.byref(ret_len)
    )
    log(f"  NTSTATUS = 0x{st & 0xFFFFFFFF:08X}  ({'成功' if st == 0 else '失败'})")
    if st == 0:
        log(f"  BaseAddress=0x{mbi.BaseAddress:X}  RegionSize=0x{mbi.RegionSize:X}  "
            f"State=0x{mbi.State:X}  Protect=0x{mbi.Protect:X}")
        log("  -> 句柄有效，NtQueryVirtualMemory 未被拦")
    log("")

    # 对比三条读路径
    log("[2] 三条读取路径对比（同一目标地址 0x7FFE0000）")
    target = 0x7FFE0000

    # A: kernel32
    buf = ctypes.create_string_buffer(16)
    got = ctypes.c_size_t(0)
    ok = k32.ReadProcessMemory(h, ctypes.c_void_p(target), buf, 16, ctypes.byref(got))
    log(f"  A) kernel32!ReadProcessMemory : {'OK' if ok else f'FAIL Win32={ctypes.get_last_error()}'}")

    # B: ntdll 原生
    buf2 = ctypes.create_string_buffer(16)
    got2 = ctypes.c_size_t(0)
    st2 = ntdll.NtReadVirtualMemory(
        h, ctypes.c_void_p(target), buf2, 16, ctypes.byref(got2)
    )
    log(f"  B) ntdll!NtReadVirtualMemory  : NTSTATUS=0x{st2 & 0xFFFFFFFF:08X} "
        f"({ 'OK' if st2 == 0 else 'FAIL' }), 读到 {got2.value} 字节")
    if st2 == 0:
        log(f"     数据: {bytes(buf2.raw[:got2.value]).hex()}")
    log("")

    # 再试一块游戏自己的地址（从 NtQueryVirtualMemory 找一块可读的）
    log("[3] 扫描地址空间，找第一块 MEM_COMMIT 且可读的区域")
    addr = 0x10000
    found = 0
    while addr < 0x7FFFFFFFFFFF and found < 3:
        st = ntdll.NtQueryVirtualMemory(
            h, ctypes.c_void_p(addr), 0,
            ctypes.byref(mbi), ctypes.sizeof(mbi), ctypes.byref(ret_len)
        )
        if st != 0:
            break
        if mbi.State == MEM_COMMIT and mbi.Protect in (0x02, 0x04, 0x20, 0x40, 0x80):
            log(f"  区域 Base=0x{mbi.BaseAddress:X} Size=0x{mbi.RegionSize:X} "
                f"Protect=0x{mbi.Protect:X}")
            b = ctypes.create_string_buffer(16)
            g = ctypes.c_size_t(0)
            s2 = ntdll.NtReadVirtualMemory(
                h, ctypes.c_void_p(mbi.BaseAddress), b, 16, ctypes.byref(g)
            )
            log(f"    NtReadVirtualMemory -> 0x{s2 & 0xFFFFFFFF:08X}, {g.value} 字节")
            if s2 == 0:
                log(f"    数据: {bytes(b.raw[:g.value]).hex()}")
            found += 1
        nxt = mbi.BaseAddress + max(mbi.RegionSize, 0x1000)
        if nxt <= addr:
            break
        addr = nxt
    if found == 0:
        log("  未找到可读区域（或 NtQueryVirtualMemory 被拦）")
    log("")

    k32.CloseHandle(h)

    log("=" * 64)
    log("判读：")
    log("  - 若 [2] B 成功而 A 失败  -> 拦截在用户态，可用原生调用绕过，dump 可行")
    log("  - 若 [2] B 也失败        -> 拦截在内核，外部读取不可行，改走注入路线")
    log("  - 若 [1] 就失败          -> 句柄本身被限制，同样只能走注入路线")
    log("=" * 64)

    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "nt_probe_result.txt")
    with open(out, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
    print(f"\n结果已写入: {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
