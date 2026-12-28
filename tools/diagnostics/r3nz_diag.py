#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
r3nz_diag.py —— R3nzSkin 只读诊断面板（L9 方案 B）

设计定位：
  这是**诊断工具**，不是注入器。它不注入、不挂钩、不写任何进程内存。
  唯一的写操作是把报告写到当前目录，且需显式 --save。

它回答四个问题：
  1. 游戏在不在跑？完整性级别多少？（决定注入器要不要提权）
  2. 注入器与 DLL 找得到吗？解析到哪个路径？
  3. 外部能不能读游戏内存？（决定是否需要走进程内扫描）
  4. 上次注入的扫描日志有没有？里面特征码命中情况如何？

用法：
  python r3nz_diag.py            打印报告到终端
  python r3nz_diag.py --save     同时写入 r3nz_diag_report.txt
  python r3nz_diag.py --gui      打开图形界面（需 tkinter）

注意：
  - 需要管理员权限才能读到游戏的完整性级别与内存可访问性。
    非管理员时仍可运行，相关项标注为"权限不足"。
  - 所有判定都基于实测，不做推测。读不到就写读不到。
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import os
import struct
import sys

# ---------------------------------------------------------------- Win32 绑定

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
advapi = ctypes.WinDLL("advapi32", use_last_error=True)
ntdll = ctypes.WinDLL("ntdll")

PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
TOKEN_QUERY = 0x0008
TokenIntegrityLevel = 25          # 不是 18（18 是 TokenElevationType）
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

INTEGRITY_RID = {
    0x0000: "Untrusted", 0x1000: "Low", 0x2000: "Medium",
    0x2100: "Medium Plus", 0x3000: "High", 0x4000: "System",
    0x5000: "Protected",
}

k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.ReadProcessMemory.restype = wt.BOOL
k32.ReadProcessMemory.argtypes = [
    wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
]
k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
k32.CreateToolhelp32Snapshot.argtypes = [wt.DWORD, wt.DWORD]
k32.Process32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(wt.LPVOID)]
k32.Process32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(wt.LPVOID)]

advapi.OpenProcessToken.restype = wt.BOOL
advapi.OpenProcessToken.argtypes = [wt.HANDLE, wt.DWORD, ctypes.POINTER(wt.HANDLE)]
advapi.GetTokenInformation.restype = wt.BOOL
advapi.GetTokenInformation.argtypes = [
    wt.HANDLE, ctypes.c_int, ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD),
]
advapi.GetSidSubAuthorityCount.restype = ctypes.POINTER(ctypes.c_ubyte)
advapi.GetSidSubAuthorityCount.argtypes = [ctypes.c_void_p]
advapi.GetSidSubAuthority.restype = ctypes.POINTER(wt.DWORD)
advapi.GetSidSubAuthority.argtypes = [ctypes.c_void_p, wt.DWORD]

ntdll.NtReadVirtualMemory.restype = ctypes.c_long
ntdll.NtReadVirtualMemory.argtypes = [
    wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
]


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


class TOKEN_MANDATORY_LABEL(ctypes.Structure):
    _fields_ = [("Sid", ctypes.c_void_p), ("Attributes", wt.DWORD)]


# ---------------------------------------------------------------- 检查项

def is_admin() -> bool:
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def find_pid(name: str):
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


def integrity_level(pid: int) -> str:
    h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return f"权限不足 (Win32={ctypes.get_last_error()})"
    tok = wt.HANDLE()
    if not advapi.OpenProcessToken(h, TOKEN_QUERY, ctypes.byref(tok)):
        err = ctypes.get_last_error()
        k32.CloseHandle(h)
        return f"读取失败 (Win32={err})"
    sz = wt.DWORD(0)
    advapi.GetTokenInformation(tok, TokenIntegrityLevel, None, 0, ctypes.byref(sz))
    result = "未知"
    if sz.value:
        buf = ctypes.create_string_buffer(sz.value)
        if advapi.GetTokenInformation(tok, TokenIntegrityLevel, buf, sz,
                                      ctypes.byref(sz)):
            lbl = ctypes.cast(buf, ctypes.POINTER(TOKEN_MANDATORY_LABEL)).contents
            sid = lbl.Sid
            if sid:
                cp = advapi.GetSidSubAuthorityCount(sid)
                if cp and cp.contents.value > 0:
                    cnt = cp.contents.value
                    rp = advapi.GetSidSubAuthority(sid, cnt - 1)
                    if rp:
                        rid = rp.contents.value
                        result = f"{INTEGRITY_RID.get(rid, hex(rid))} (0x{rid:X})"
    k32.CloseHandle(tok)
    k32.CloseHandle(h)
    return result


def can_read_memory(pid: int) -> str:
    """尝试用原生 NtReadVirtualMemory 读 16 字节，判断外部读取是否可行。"""
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        return f"句柄获取失败 (Win32={ctypes.get_last_error()})"
    buf = ctypes.create_string_buffer(16)
    got = ctypes.c_size_t(0)
    st = ntdll.NtReadVirtualMemory(
        h, ctypes.c_void_p(0x7FFE0000), buf, 16, ctypes.byref(got)
    )
    k32.CloseHandle(h)
    if st == 0:
        return f"可读 (读到 {got.value} 字节)"
    return f"被拒 NTSTATUS=0x{st & 0xFFFFFFFF:08X}"


def self_dir() -> str:
    return os.path.dirname(os.path.abspath(__file__))


def find_injector() -> str | None:
    """在常见位置找 R3nzSkin_Injector.exe。"""
    candidates = [
        os.path.join(self_dir(), "R3nzSkin_Injector.exe"),
        os.path.join(self_dir(), "..", "..", "artifacts", "p3-injector",
                     "R3nzSkin_Injector.exe"),
        os.path.join(self_dir(), "..", "artifacts", "p3-injector",
                     "R3nzSkin_Injector.exe"),
    ]
    for c in candidates:
        c = os.path.normpath(c)
        if os.path.isfile(c):
            return c
    return None


def find_dll() -> str | None:
    candidates = [
        os.path.join(self_dir(), "R3nzSkin.dll"),
        os.path.join(self_dir(), "..", "..", "artifacts", "p3-injector",
                     "R3nzSkin.dll"),
        os.path.join(self_dir(), "..", "artifacts", "p3-injector",
                     "R3nzSkin.dll"),
    ]
    for c in candidates:
        c = os.path.normpath(c)
        if os.path.isfile(c):
            return c
    return None


def read_reg_lol_path() -> str | None:
    """读 HKCU\\SOFTWARE\\Tencent\\LOL 的 InstallPath / InstallLocation。"""
    import winreg
    for root in (winreg.HKEY_CURRENT_USER, winreg.HKEY_LOCAL_MACHINE):
        for val in ("InstallPath", "InstallLocation"):
            try:
                with winreg.OpenKey(root, r"SOFTWARE\Tencent\LOL") as k:
                    v, _ = winreg.QueryValueEx(k, val)
                    if v and v.strip():
                        return v
            except OSError:
                continue
    return None


def sig_log_path() -> str:
    # R1：r3nz_sig.log 默认不再产生；只有游戏进程环境里显式设置
    # R3NZSKIN_DIAG_LOG=1 时才写入 %TEMP%\\r3nz_sig.log（单落点、无回退）。
    return os.path.join(os.environ.get("TEMP", "."), "r3nz_sig.log")


def summarize_sig_log(path: str):
    """解析 r3nz_sig.log，返回 (存在, 摘要行列表)。"""
    if not os.path.isfile(path):
        return False, []
    lines = []
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for raw in f:
                s = raw.rstrip("\n")
                if s.startswith("#") or s.startswith("["):
                    lines.append(s)
    except OSError as e:
        return True, [f"<读取失败: {e}>"]
    return True, lines


def pe_arch(path: str) -> str:
    try:
        with open(path, "rb") as f:
            head = f.read(0x400)
        if head[:2] != b"MZ":
            return "非 PE"
        e = struct.unpack_from("<I", head, 0x3C)[0]
        if e + 6 > len(head):
            return "头部不完整"
        m = struct.unpack_from("<H", head, e + 4)[0]
        return {0x8664: "x64", 0x14C: "x86", 0xAA64: "ARM64"}.get(m, hex(m))
    except OSError:
        return "读取失败"


# ---------------------------------------------------------------- 报告

def build_report() -> list[tuple[str, str, str]]:
    """返回 [(检查项, 结果, 说明)]。"""
    rows = []

    # 1 权限
    adm = is_admin()
    rows.append(("当前会话是管理员", "是" if adm else "否",
                 "游戏为 High 完整性，非管理员无法注入" if not adm else "满足注入前提"))

    # 2 游戏进程
    pids = find_pid("League of Legends.exe")
    if not pids:
        rows.append(("游戏进程", "未运行", "需进入对局才有该进程"))
        game_state = None
    else:
        pid = pids[0]
        rows.append(("游戏进程", f"运行中 PID={pid}",
                     f"共 {len(pids)} 个实例" if len(pids) > 1 else ""))
        rows.append(("游戏完整性级别", integrity_level(pid), "High 则注入器必须提权"))
        rows.append(("外部读内存", can_read_memory(pid),
                     "被拒属正常，说明须走进程内扫描"))
        game_state = pid

    # 3 注入器与 DLL
    inj = find_injector()
    rows.append(("注入器", inj or "未找到",
                 pe_arch(inj) if inj else "把 R3nzSkin_Injector.exe 放到工具目录"))
    dll = find_dll()
    rows.append(("DLL", dll or "未找到",
                 pe_arch(dll) if dll else "把 R3nzSkin.dll 放到注入器同目录"))

    # 4 注册表
    reg = read_reg_lol_path()
    rows.append(("注册表 Tencent\\LOL", reg or "未找到",
                 "注入器用它兜底解析 DLL 路径"))

    # 5 扫描日志
    p = sig_log_path()
    exists, summary = summarize_sig_log(p)
    if exists:
        rows.append(("扫描日志", f"存在 {p}", f"{len(summary)} 行"))
    else:
        rows.append(("扫描日志", f"不存在 {p}", "注入成功并初始化后才会生成"))

    return rows


def print_report(rows) -> None:
    w1 = max(len(r[0]) for r in rows) + 2
    print("=" * 78)
    print("R3nzSkin 只读诊断（不注入、不挂钩、不写进程内存）")
    print("=" * 78)
    for name, value, note in rows:
        print(f"{name:<{w1}} {value}")
        if note:
            print(f"{'':<{w1}} └─ {note}")
    print("=" * 78)


def save_report(rows, out: str) -> None:
    w1 = max(len(r[0]) for r in rows) + 2
    with open(out, "w", encoding="utf-8") as f:
        f.write("R3nzSkin 只读诊断报告\n")
        f.write("=" * 78 + "\n")
        for name, value, note in rows:
            f.write(f"{name:<{w1}} {value}\n")
            if note:
                f.write(f"{'':<{w1}} └─ {note}\n")
        f.write("=" * 78 + "\n")


def run_gui(rows) -> int:
    try:
        import tkinter as tk
        from tkinter import ttk
    except ImportError:
        print("tkinter 不可用，退回终端模式")
        print_report(rows)
        return 0

    root = tk.Tk()
    root.title("R3nzSkin 只读诊断")
    root.geometry("860x460")

    tk.Label(root, text="只读诊断：不注入、不挂钩、不写进程内存",
             anchor="w", fg="#666").pack(fill="x", padx=10, pady=(8, 4))

    frame = ttk.Frame(root)
    frame.pack(fill="both", expand=True, padx=10, pady=4)

    tree = ttk.Treeview(frame, columns=("value", "note"), show="tree headings")
    tree.heading("#0", text="检查项")
    tree.heading("value", text="结果")
    tree.heading("note", text="说明")
    tree.column("#0", width=180, stretch=False)
    tree.column("value", width=400)
    tree.column("note", width=240)

    for name, value, note in rows:
        tree.insert("", "end", text=name, values=(value, note))

    sb = ttk.Scrollbar(frame, orient="vertical", command=tree.yview)
    tree.configure(yscrollcommand=sb.set)
    tree.pack(side="left", fill="both", expand=True)
    sb.pack(side="right", fill="y")

    bar = ttk.Frame(root)
    bar.pack(fill="x", padx=10, pady=8)

    def refresh():
        for i in tree.get_children():
            tree.delete(i)
        for name, value, note in build_report():
            tree.insert("", "end", text=name, values=(value, note))

    def save():
        from tkinter import messagebox
        out = os.path.join(os.getcwd(), "r3nz_diag_report.txt")
        save_report(build_report(), out)
        messagebox.showinfo("已保存", out)

    ttk.Button(bar, text="刷新", command=refresh).pack(side="left")
    ttk.Button(bar, text="保存报告", command=save).pack(side="left", padx=6)
    ttk.Button(bar, text="关闭", command=root.destroy).pack(side="right")

    root.mainloop()
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--save", action="store_true", help="写入 r3nz_diag_report.txt")
    ap.add_argument("--gui", action="store_true", help="打开图形界面（需 tkinter）")
    args = ap.parse_args()

    if sys.platform != "win32":
        print("仅支持 Windows")
        return 2

    rows = build_report()

    if args.gui:
        return run_gui(rows)

    print_report(rows)
    if args.save:
        out = os.path.join(os.getcwd(), "r3nz_diag_report.txt")
        save_report(rows, out)
        print(f"已保存: {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
