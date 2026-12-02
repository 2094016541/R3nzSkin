#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
probe_protection.py —— 判定目标进程的保护级别与可访问性（只读）

背景：即使以管理员运行，EnumProcessModulesEx 与 Toolhelp32 都返回 Win32=5。
这说明不是"权限不够"，而是目标进程受到更强的保护（PPL/PP 或 ACE 驱动的保护）。

本工具逐项探测，给出确切结论：
  1. OpenProcess 各权限组合是否成功
  2. 能否 ReadProcessMemory（读 1 字节）
  3. 能否枚举模块（三种方式）
  4. 进程的 ProtectionLevel（若可查）

用法：
  python probe_protection.py --pid <PID>
  python probe_protection.py -n "League of Legends.exe"
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import os
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll", use_last_error=True)

PROCESS_TERMINATE = 0x0001
PROCESS_VM_READ = 0x0010
PROCESS_VM_WRITE = 0x0020
PROCESS_VM_OPERATION = 0x0008
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_SUSPEND_RESUME = 0x0800
SYNCHRONIZE = 0x00100000

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.ReadProcessMemory.restype = wt.BOOL
k32.ReadProcessMemory.argtypes = [
    wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
]

TH32CS_SNAPPROCESS = 0x2
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value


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


def is_admin() -> bool:
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def find_pid(name: str):
    k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
    k32.CreateToolhelp32Snapshot.argtypes = [wt.DWORD, wt.DWORD]
    k32.Process32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    k32.Process32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]

    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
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


def try_open(pid: int, access: int, label: str) -> bool:
    h = k32.OpenProcess(access, False, pid)
    if h:
        k32.CloseHandle(h)
        print(f"  [ OK ] OpenProcess({label}) -> 句柄有效")
        return True
    err = ctypes.get_last_error()
    print(f"  [FAIL] OpenProcess({label}) -> Win32={err}")
    return False


def try_read(h, base: int, size: int) -> bool:
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t(0)
    ok = k32.ReadProcessMemory(h, ctypes.c_void_p(base), buf, size, ctypes.byref(got))
    if ok:
        print(f"  [ OK ] ReadProcessMemory({size} 字节 @ 0x{base:X}) -> 读到 {got.value} 字节")
        return True
    err = ctypes.get_last_error()
    print(f"  [FAIL] ReadProcessMemory -> Win32={err}")
    return False


def query_protection(pid: int):
    """用 NtQueryInformationProcess(ProcessProtectionInformation=61) 查保护级别。"""
    h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        print("  [FAIL] 无法打开进程查询保护级别")
        return

    ProcessProtectionInformation = 61
    buf = (ctypes.c_ubyte * 16)()
    ret_len = wt.DWORD(0)
    ntdll.NtQueryInformationProcess.restype = ctypes.c_long
    ntdll.NtQueryInformationProcess.argtypes = [
        wt.HANDLE, ctypes.c_int, ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD),
    ]
    st = ntdll.NtQueryInformationProcess(
        h, ProcessProtectionInformation, ctypes.byref(buf), 16, ctypes.byref(ret_len)
    )
    k32.CloseHandle(h)

    if st != 0:
        print(f"  [FAIL] NtQueryInformationProcess 返回 NTSTATUS=0x{st & 0xFFFFFFFF:08X}")
        return

    raw = bytes(buf[:ret_len.value if ret_len.value else 16])
    print(f"  [ OK ] ProtectionLevel 原始字节: {raw.hex()}")
    if raw:
        level = raw[0]
        sig = raw[1] if len(raw) > 1 else 0
        types = {0: "None", 1: "Light (PPL)", 2: "Full (PP)", 3: "Max"}
        sigs = {0: "None", 1: "Authenticode", 2: "CodeGen", 4: "Antimalware",
                8: "Lsa", 16: "Windows", 32: "WinTcb", 64: "WinSystem", 128: "App"}
        print(f"          保护类型: {types.get(level, level)}")
        print(f"          签名者:   {sigs.get(sig, sig)}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pid", type=int, default=0)
    ap.add_argument("-n", "--name", default="League of Legends.exe")
    args = ap.parse_args()

    print("=" * 60)
    print(f"当前会话是管理员: {'是' if is_admin() else '否'}")
    print("=" * 60)

    if args.pid:
        pids = [args.pid]
    else:
        pids = find_pid(args.name)
        if not pids:
            print(f"未找到进程: {args.name}")
            return 5

    pid = pids[0]
    print(f"目标 PID: {pid}\n")

    print("[1] OpenProcess 各权限组合")
    ok_query = try_open(pid, PROCESS_QUERY_LIMITED_INFORMATION, "QUERY_LIMITED_INFORMATION")
    ok_query_full = try_open(pid, PROCESS_QUERY_INFORMATION, "QUERY_INFORMATION")
    ok_read = try_open(pid, PROCESS_VM_READ, "VM_READ")
    ok_rw = try_open(pid, PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION,
                     "VM_READ|VM_WRITE|VM_OPERATION")
    ok_all = try_open(pid, 0x1FFFFF, "ALL_ACCESS(0x1FFFFF)")

    print("\n[2] 进程保护级别")
    query_protection(pid)

    print("\n[3] 实际读取内存")
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if h:
        # 尝试读进程 PEB 附近（用 GetModuleHandle 无法，改为读一个大概率有效的地址）
        # 先尝试读主模块基址：从 PEB 拿 ImageBaseAddress 需要 ReadProcessMemory，
        # 这里直接尝试常见基址范围不可靠，改为读 TEB/PEB 通过 NtQueryInformationProcess
        ok = try_read(h, 0x10000, 16)   # 低地址通常不可读，用于观察错误码
        try_read(h, 0x7FFE0000, 16)     # KUSER_SHARED_DATA，通常可读
        k32.CloseHandle(h)
    else:
        print(f"  [FAIL] 无法以 VM_READ 打开 (Win32={ctypes.get_last_error()})")

    print("\n[4] 模块枚举")
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if h:
        mods = (wt.HMODULE * 1024)()
        needed = wt.DWORD(0)
        psapi.EnumProcessModulesEx.restype = wt.BOOL
        psapi.EnumProcessModulesEx.argtypes = [
            wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD,
            ctypes.POINTER(wt.DWORD), wt.DWORD,
        ]
        if psapi.EnumProcessModulesEx(h, mods, ctypes.sizeof(mods),
                                      ctypes.byref(needed), 0x03):
            print(f"  [ OK ] EnumProcessModulesEx -> {needed.value // 8} 个模块")
        else:
            print(f"  [FAIL] EnumProcessModulesEx -> Win32={ctypes.get_last_error()}")
        k32.CloseHandle(h)
    else:
        print("  [FAIL] 无句柄")

    print()
    print("=" * 60)
    print("判定要点：")
    print("  - 若 OpenProcess(QUERY_LIMITED) 成功但 VM_READ / 枚举失败")
    print("    → 进程受保护（PPL/PP），内存读写被内核拒绝，不是权限问题")
    print("  - 若是这种情况，靠 ReadProcessMemory 扫特征码的方案在本机不可行")
    print("=" * 60)
    return 0


if __name__ == "__main__":
    sys.exit(main())
