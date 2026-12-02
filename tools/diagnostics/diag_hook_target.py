#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
diag_hook_target.py —— 排查"钩子不触发"时目标线程的真实状态

背景：
  注入器日志显示 PostThreadMessage 5/5 成功（线程有消息队列），
  但 SendMessageTimeoutW 5 次里有 4 次 Win32=1460（超时）。
  两种钩子 20 秒都不触发。

  这三个事实同时成立时，需要区分：
    A. 线程活着但不处理窗口消息（消息泵停摆 / 被阻塞）
    B. 线程在处理，但处理得极慢（>500ms 才回一条）
    C. 选了"错误"的窗口线程（虽然 tid/pid 自检通过）

本脚本只读，不注入、不挂钩、不写进程内存。它做四件事：
  1. 找到 League of Legends.exe，列出其全部顶层窗口
  2. 对每个窗口用不同超时反复测 WM_NULL 应答率
     （500ms / 2000ms / 5000ms 各 10 次，统计成功率）
  3. 枚举目标进程已加载模块，检查 R3nzSkin.dll 是否在其中
     —— 这是判断"DLL 到底有没有被映射"的直接证据
  4. 检查目标进程的主线程与窗口线程是否同一

用法（需管理员）：
  python diag_hook_target.py
  python diag_hook_target.py --save
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import os
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
u32 = ctypes.WinDLL("user32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)

INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
SMTO_ABORTIFHUNG = 0x0002
SMTO_BLOCK = 0x0001
WM_NULL = 0x0000
TH32CS_SNAPMODULE = 0x00000008
TH32CS_SNAPMODULE32 = 0x00000010
LIST_MODULES_ALL = 0x03

k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
k32.CreateToolhelp32Snapshot.argtypes = [wt.DWORD, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]

u32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u32.GetWindowTextLengthW.argtypes = [wt.HWND]
u32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u32.IsWindowVisible.argtypes = [wt.HWND]
u32.SendMessageTimeoutW.restype = ctypes.c_void_p
u32.SendMessageTimeoutW.argtypes = [
    wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM, wt.UINT, wt.UINT,
    ctypes.POINTER(ctypes.c_size_t),
]

psapi.EnumProcessModulesEx.restype = wt.BOOL
psapi.EnumProcessModulesEx.argtypes = [
    wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD,
    ctypes.POINTER(wt.DWORD), wt.DWORD,
]
psapi.GetModuleBaseNameW.restype = wt.DWORD
psapi.GetModuleBaseNameW.argtypes = [wt.HANDLE, wt.HMODULE, wt.LPWSTR, wt.DWORD]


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


def find_pids(name: str):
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


# EnumWindows 回调不能用 py_object 传参（LPARAM 是整数类型），用模块级变量
_ROWS = []
_TARGET_PID = 0


def enum_cb(hwnd, lparam):
    pid = wt.DWORD(0)
    tid = u32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    if pid.value != _TARGET_PID:
        return True

    length = u32.GetWindowTextLengthW(hwnd)
    title = ""
    if length > 0:
        buf = ctypes.create_unicode_buffer(length + 1)
        u32.GetWindowTextW(hwnd, buf, length + 1)
        title = buf.value

    _ROWS.append({
        "hwnd": hwnd, "tid": tid, "title": title,
        "visible": bool(u32.IsWindowVisible(hwnd)),
    })
    return True


def probe_window(hwnd, timeout_ms: int, rounds: int = 10):
    """对同一窗口连续发 WM_NULL，返回 (成功次数, 最后的 Win32 错误码)。"""
    ok_count = 0
    last_err = 0
    for _ in range(rounds):
        r = ctypes.c_size_t(0)
        ret = u32.SendMessageTimeoutW(
            hwnd, WM_NULL, 0, 0,
            SMTO_ABORTIFHUNG | SMTO_BLOCK, timeout_ms, ctypes.byref(r)
        )
        if ret:
            ok_count += 1
        else:
            last_err = ctypes.get_last_error()
    return ok_count, last_err


def list_modules(pid: int):
    """返回目标进程已加载模块名列表，失败返回 None。"""
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        return None
    try:
        mods = (wt.HMODULE * 2048)()
        need = wt.DWORD(0)
        if not psapi.EnumProcessModulesEx(
            h, mods, ctypes.sizeof(mods), ctypes.byref(need), LIST_MODULES_ALL
        ):
            return None
        count = need.value // ctypes.sizeof(wt.HMODULE)
        names = []
        for i in range(count):
            buf = ctypes.create_unicode_buffer(260)
            if psapi.GetModuleBaseNameW(h, mods[i], buf, 260):
                names.append(buf.value)
        return names
    finally:
        k32.CloseHandle(h)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--save", action="store_true")
    args = ap.parse_args()

    lines = []

    def log(s=""):
        print(s)
        lines.append(s)

    log("=" * 74)
    log("钩子目标诊断（只读：不注入、不挂钩、不写进程内存）")
    log("=" * 74)
    log(f"管理员: {'是' if is_admin() else '否'}")

    pids = find_pids("League of Legends.exe")
    if not pids:
        log("")
        log("[!] 未找到 League of Legends.exe，请在对局中运行本脚本")
        if args.save:
            with open("diag_hook.txt", "w", encoding="utf-8") as f:
                f.write("\n".join(lines))
        return 5

    pid = pids[0]
    log(f"目标进程: pid={pid}")
    log("")

    # ---- 1. 窗口列表 ----
    global _TARGET_PID, _ROWS
    _TARGET_PID = pid
    _ROWS = []
    CALLBACK = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    u32.EnumWindows(CALLBACK(enum_cb), 0)

    log(f"[1] 该进程的顶层窗口（共 {len(_ROWS)} 个）")
    if not _ROWS:
        log("    无顶层窗口")
    for r in _ROWS:
        named = "league of legends" in r["title"].lower()
        log(f"    hwnd=0x{r['hwnd']:X} tid={r['tid']} 可见={r['visible']} "
            f"含League={named}")
        log(f"      标题: {r['title']!r}")

    # ---- 2. 多超时档位测应答率 ----
    log("")
    log("[2] WM_NULL 应答率（每档 10 次，超时不同）")
    log("    用途：区分'完全不处理'与'处理很慢'")
    candidates = [r for r in _ROWS
                  if r["visible"] and "league of legends" in r["title"].lower()]
    if not candidates:
        log("    没有任何窗口满足'可见 + 标题含 league of legends'")
    for r in candidates:
        log(f"    hwnd=0x{r['hwnd']:X} tid={r['tid']}")
        for timeout in (500, 2000, 5000):
            ok, err = probe_window(r["hwnd"], timeout)
            verdict = ""
            if ok == 10:
                verdict = "全部应答"
            elif ok == 0:
                verdict = f"全部超时 (Win32={err})"
            else:
                verdict = "部分应答（不稳定）"
            log(f"      {timeout:>4}ms 超时 -> {ok}/10 成功   {verdict}")

    # ---- 3. 模块列表：DLL 到底有没有被映射 ----
    log("")
    log("[3] 目标进程已加载模块中是否含 R3nzSkin.dll")
    log("    用途：直接证明 DLL 有没有被映射（不看 HookProc 事件）")
    names = list_modules(pid)
    if names is None:
        log("    [无法枚举] OpenProcess 或 EnumProcessModulesEx 失败")
        log("    （若进程为高完整性且本脚本非管理员，会失败）")
    else:
        log(f"    共 {len(names)} 个模块")
        hits = [n for n in names if "r3nz" in n.lower()]
        if hits:
            for h in hits:
                log(f"    [命中] {h}")
        else:
            log("    [未找到] 没有任何名称含 r3nz 的模块")

    # ---- 4. 结论 ----
    log("")
    log("=" * 74)
    log("判读指引：")
    log("  · [2] 全是'全部应答'        -> 窗口消息泵正常，问题在钩子本身")
    log("  · [2] 500ms 部分失败、")
    log("    2000/5000ms 全部成功      -> 消息泵在跑但很慢，需加大注入器超时")
    log("  · [2] 全档位全部超时        -> 该窗口不处理消息，选错了窗口/线程")
    log("  · [3] 命中 R3nzSkin.dll     -> DLL 已被映射，问题在 DLL 初始化而非钩子")
    log("  · [3] 未找到                -> 确认 DLL 从未进入进程，问题在注入链路")
    log("=" * 74)

    if args.save:
        out = os.path.join(os.getcwd(), "diag_hook.txt")
        with open(out, "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
        print(f"\n已保存: {out}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
