#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
diag_inject_target.py —— 诊断注入器为什么找不到游戏窗口

注入器的判定条件是：
  1. 进程名 == "League of Legends.exe"
  2. 该进程拥有至少一个顶层窗口
  3. 窗口标题非空
  4. 该窗口能在 1 秒内应答 WM_NULL

任一条不满足，"正在等待" 就会一直刷。

本脚本把四条逐项打印出来，直接指出卡在哪。

用法（需要管理员，因为要读高完整性进程的窗口）：
  python diag_inject_target.py
  python diag_inject_target.py --save     同时写入 diag_target.txt
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import os
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
u32 = ctypes.WinDLL("user32", use_last_error=True)

INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
k32.CreateToolhelp32Snapshot.argtypes = [wt.DWORD, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]

u32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u32.GetWindowTextLengthW.argtypes = [wt.HWND]
u32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u32.IsWindowVisible.argtypes = [wt.HWND]
u32.SendMessageTimeoutW.restype = ctypes.c_void_p
u32.SendMessageTimeoutW.argtypes = [
    wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM, wt.UINT, wt.UINT,
    ctypes.POINTER(ctypes.c_size_t),
]
u32.EnumWindows.argtypes = [ctypes.c_void_p, wt.LPARAM]

SMTO_ABORTIFHUNG = 0x0002
SMTO_BLOCK = 0x0001
WM_NULL = 0x0000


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


def list_processes(name: str):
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
            out.append((e.th32ProcessID, e.cntThreads))
        ok = k32.Process32NextW(snap, ctypes.byref(e))
    k32.CloseHandle(snap)
    return out


class Ctx:
    def __init__(self, pid):
        self.pid = pid
        self.rows = []


# EnumWindows 的回调通过 C 函数指针调用，ctypes 的 py_object 传参在
# Windows 上会崩（LPARAM 无法安全承载 PyObject*）。改用模块级变量传上下文。
_CUR: Ctx | None = None


def enum_cb(hwnd, lparam):
    s = _CUR
    if s is None:
        return True

    pid = wt.DWORD(0)
    tid = u32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    if pid.value != s.pid:
        return True

    length = u32.GetWindowTextLengthW(hwnd)
    title = ""
    if length > 0:
        buf = ctypes.create_unicode_buffer(length + 1)
        u32.GetWindowTextW(hwnd, buf, length + 1)
        title = buf.value

    visible = bool(u32.IsWindowVisible(hwnd))

    answered = False
    if title:
        result = ctypes.c_size_t(0)
        r = u32.SendMessageTimeoutW(
            hwnd, WM_NULL, 0, 0,
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, ctypes.byref(result)
        )
        answered = bool(r)

    s.rows.append({
        "hwnd": hwnd, "tid": tid, "title": title,
        "len": length, "visible": visible, "answered": answered,
    })
    return True


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--save", action="store_true")
    args = ap.parse_args()

    lines = []

    def log(s=""):
        print(s)
        lines.append(s)

    log("=" * 68)
    log("注入目标诊断")
    log("=" * 68)
    log(f"管理员: {'是' if is_admin() else '否'}")

    # 1. 进程
    procs = list_processes("League of Legends.exe")
    log("")
    log("[1] 进程 League of Legends.exe")
    if not procs:
        log("    未找到")
        log("    -> 注入器会一直打印“正在等待”。请确认已进入对局（不是大厅）。")
    else:
        log(f"    找到 {len(procs)} 个")
        for pid, threads in procs:
            log(f"      pid={pid}  线程数={threads}")

    # 也顺带列出客户端，便于区分
    clients = list_processes("LeagueClient.exe")
    log("")
    log("[2] 对照：LeagueClient.exe（大厅客户端，注入器不认这个）")
    if clients:
        for pid, threads in clients:
            log(f"      pid={pid}  线程数={threads}")
    else:
        log("    未找到")

    # 3. 窗口
    if procs:
        pid = procs[0][0]
        log("")
        log(f"[3] pid={pid} 的顶层窗口")

        ctx = Ctx(pid)
        global _CUR
        _CUR = ctx

        # EnumWindows 需要一个真正的函数指针
        CALLBACK = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
        cb = CALLBACK(enum_cb)
        u32.EnumWindows(cb, 0)

        if not ctx.rows:
            log("    没有顶层窗口")
            log("    -> 注入器会一直等待。可能游戏还在加载，或窗口属于其他线程。")
        else:
            for r in ctx.rows:
                named = "league of legends" in r["title"].lower()
                score = (1 if r["visible"] else 0) + (2 if named else 0)
                log(f"      hwnd=0x{r['hwnd']:X} tid={r['tid']}")
                log(f"        标题: {r['title']!r}  长度={r['len']}")
                log(f"        可见={r['visible']}  含League字样={named}  应答WM_NULL={r['answered']}")
                log(f"        打分={score}")

                if not r["len"]:
                    log("        [卡点] 标题为空 -> 注入器跳过")
                elif not r["answered"]:
                    log("        [卡点] 不应答 WM_NULL -> 注入器会跳过（线程未泵消息）")
                else:
                    log("        [可用] 这个窗口满足注入条件")

    # 4. 结论
    log("")
    log("=" * 68)
    log("判读：")
    log("  找不到进程            -> 游戏未真正启动，或进程名不同")
    log("  有进程但无顶层窗口    -> 加载中；等待或检查是否有遮罩")
    log("  有窗口但标题为空      -> 注入器会跳过该窗口")
    log("  有窗口但不应答 WM_NULL-> 该线程没在跑消息循环，注入器会跳过")
    log("  有可用窗口            -> 注入器应能捕获；若仍等待，说明另有原因")
    log("=" * 68)

    if args.save:
        out = os.path.join(os.getcwd(), "diag_target.txt")
        with open(out, "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
        print(f"\n已保存: {out}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
