#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
diag_lol.py —— 一键诊断：以管理员运行，自动找游戏进程并输出访问能力报告

本脚本只回答"哪些操作被拒绝"，**不负责给拒绝归因**。
若要判定拦截层级（用户态 hook 还是内核 Native API），需配合 nt_probe.py 一起看。

实测记录（本项目 2026-12，游戏 16.23.840.6595）：
  - ProtectionLevel 读出为 None —— 进程并未受 PPL/PP 保护
  - kernel32!ReadProcessMemory   失败 Win32=5
  - ntdll!NtReadVirtualMemory    失败 NTSTATUS=0xC0000022 (STATUS_ACCESS_DENIED)

即：拒绝发生在内核 Native API 层，但进程本身不是 PPL。
早期版本的判读文字把这种组合直接写成"进程受保护(PPL)"，并不准确，已修正。

本脚本自动：
  1. 检查是否管理员；不是则以 runas 重启自己
  2. 找 League of Legends.exe
  3. 逐项探测 OpenProcess / ReadProcessMemory / 模块枚举 / ProtectionLevel
  4. 把结果同时打印并写入 diag_result.txt

用法（双击或命令行均可）：
  python diag_lol.py
"""

from __future__ import annotations

import ctypes
import ctypes.wintypes as wt
import os
import sys

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "diag_result.txt")

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll", use_last_error=True)

PROCESS_VM_READ = 0x0010
PROCESS_VM_WRITE = 0x0020
PROCESS_VM_OPERATION = 0x0008
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.ReadProcessMemory.restype = wt.BOOL
k32.ReadProcessMemory.argtypes = [
    wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
]

INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

lines = []


def log(s=""):
    print(s)
    lines.append(s)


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


def relaunch():
    script = os.path.abspath(sys.argv[0])
    rc = ctypes.windll.shell32.ShellExecuteW(
        None, "runas", sys.executable, f'"{script}"', None, 1
    )
    if rc > 32:
        print("已请求管理员权限，请在新窗口查看结果。")
        return 0
    print(f"提权失败（返回 {rc}）。请手动以管理员身份打开 PowerShell 后运行本脚本。")
    return 6


def find_pid(name: str):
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
    if not is_admin():
        log("当前不是管理员，正在请求提权……")
        return relaunch()

    log("=" * 64)
    log("LOL 进程保护级别诊断")
    log("=" * 64)
    log(f"管理员: 是")

    pids = find_pid("League of Legends.exe")
    if not pids:
        log("未找到 League of Legends.exe。请先进入对局（训练模式即可），再运行本脚本。")
        with open(OUT, "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
        return 5

    pid = pids[0]
    log(f"目标 PID: {pid}")
    log("")

    # ---- 1. OpenProcess ----
    log("[1] OpenProcess 权限探测")
    combos = [
        ("QUERY_LIMITED_INFORMATION", PROCESS_QUERY_LIMITED_INFORMATION),
        ("QUERY_INFORMATION", PROCESS_QUERY_INFORMATION),
        ("VM_READ", PROCESS_VM_READ),
        ("VM_READ|VM_WRITE|VM_OPERATION",
         PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION),
        ("ALL_ACCESS(0x1FFFFF)", 0x1FFFFF),
    ]
    handles = {}
    for label, acc in combos:
        h = k32.OpenProcess(acc, False, pid)
        if h:
            log(f"  [ OK ] {label}")
            handles[label] = h
        else:
            log(f"  [FAIL] {label} -> Win32={ctypes.get_last_error()}")
    log("")

    # ---- 2. 保护级别 ----
    log("[2] 进程保护级别 (NtQueryInformationProcess / ProcessProtectionInformation)")
    hq = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if hq:
        buf = (ctypes.c_ubyte * 16)()
        ret = wt.DWORD(0)
        ntdll.NtQueryInformationProcess.restype = ctypes.c_long
        ntdll.NtQueryInformationProcess.argtypes = [
            wt.HANDLE, ctypes.c_int, ctypes.c_void_p, wt.DWORD,
            ctypes.POINTER(wt.DWORD),
        ]
        st = ntdll.NtQueryInformationProcess(
            hq, 61, ctypes.byref(buf), 16, ctypes.byref(ret)
        )
        k32.CloseHandle(hq)
        if st == 0:
            raw = bytes(buf[:ret.value if ret.value else 16])
            log(f"  原始: {raw.hex()}")
            level = raw[0] if raw else 0
            sig = raw[1] if len(raw) > 1 else 0
            types = {0: "None (未受保护)", 1: "Light (PPL)",
                     2: "Full (PP)", 3: "Max"}
            log(f"  保护类型: {types.get(level, level)}")
            log(f"  签名者字节: {sig}")
        else:
            log(f"  [FAIL] NTSTATUS=0x{st & 0xFFFFFFFF:08X}")
    else:
        log(f"  [FAIL] 无法打开进程 Win32={ctypes.get_last_error()}")
    log("")

    # ---- 3. 读内存 ----
    log("[3] ReadProcessMemory 实测")
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if h:
        for addr, note in ((0x7FFE0000, "KUSER_SHARED_DATA(系统页)"),
                           (0x400000, "常见 x86 基址"),
                           (0x140000000, "x64 常见基址")):
            b = ctypes.create_string_buffer(16)
            got = ctypes.c_size_t(0)
            ok = k32.ReadProcessMemory(h, ctypes.c_void_p(addr), b, 16,
                                       ctypes.byref(got))
            if ok:
                log(f"  [ OK ] 0x{addr:X} ({note}) 读到 {got.value} 字节: "
                    f"{bytes(b.raw[:got.value]).hex()}")
            else:
                log(f"  [FAIL] 0x{addr:X} ({note}) -> Win32={ctypes.get_last_error()}")
        k32.CloseHandle(h)
    else:
        log(f"  [FAIL] 无法以 VM_READ 打开 Win32={ctypes.get_last_error()}")
    log("")

    # ---- 4. 模块枚举 ----
    log("[4] 模块枚举")
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if h:
        mods = (wt.HMODULE * 1024)()
        need = wt.DWORD(0)
        psapi.EnumProcessModulesEx.restype = wt.BOOL
        psapi.EnumProcessModulesEx.argtypes = [
            wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD,
            ctypes.POINTER(wt.DWORD), wt.DWORD,
        ]
        if psapi.EnumProcessModulesEx(h, mods, ctypes.sizeof(mods),
                                      ctypes.byref(need), 0x03):
            log(f"  [ OK ] EnumProcessModulesEx -> {need.value // 8} 个模块")
        else:
            log(f"  [FAIL] EnumProcessModulesEx -> Win32={ctypes.get_last_error()}")
        k32.CloseHandle(h)
    else:
        log("  [FAIL] 无句柄")

    for label, hh in handles.items():
        k32.CloseHandle(hh)

    log("")
    log("=" * 64)
    log("结论判读（本脚本只描述现象，归因需结合 nt_probe.py）：")
    log("  情形 1：[2] 显示 ProtectionLevel 非 None")
    log("          -> 进程确实受 PPL/PP 保护，外部读写不可行")
    log("  情形 2：[2] 显示 ProtectionLevel = None，但 [3] 全部 Win32=5")
    log("          -> 进程未受 PPL 保护，拒绝来自其他机制。")
    log("             请运行 nt_probe.py 对比 ntdll!NtReadVirtualMemory：")
    log("             · 若 NTSTATUS=0xC0000022 -> 拒绝发生在内核 Native API 层")
    log("             · 若 NTSTATUS=0x00000000 -> 仅用户态 API 被 hook")
    log("  情形 3：[1] 的 VM_READ 就失败 Win32=5")
    log("          -> 连句柄都拿不到，需先解决权限/完整性级别")
    log("  情形 4：[3] 部分成功（如 KUSER_SHARED_DATA OK，其他失败）")
    log("          -> 正常现象，需看具体目标地址是否有效")
    log("=" * 64)

    with open(OUT, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
    print(f"\n结果已写入: {OUT}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
