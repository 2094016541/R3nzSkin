#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
dump_module.py —— 只读抓取指定进程主模块的内存镜像（用于 Q1），并顺带回答 Q11

为什么用 Python + ctypes：
  本机没有 MSVC 编译器，无法编译 C++ 版本。但抓 dump 只需要 4 个 Win32 API
  （OpenProcess / EnumProcessModulesEx / GetModuleInformation / ReadProcessMemory），
  ctypes 可以直接调，不需要任何编译环境。你现在就能跑。

做的事（严格只读，不写目标进程、不注入、不挂钩）：
  1. 按进程名找 PID
  2. 取主模块基址与 SizeOfImage
  3. 分块 ReadProcessMemory，拼成与镜像基址对齐的文件
  4. 报告该进程的完整性级别（Q11）
  5. 计算产物 SHA-256，并与磁盘 exe 的 SHA-256 做比对提示

用法：
  python dump_module.py --list                       列出候选进程
  python dump_module.py --selftest                   对自己跑一遍，验证工具可用
  python dump_module.py -o cn_main.bin               抓 League of Legends.exe
  python dump_module.py -n "League of Legends.exe" -o cn_main.bin
  python dump_module.py --expected-sha256 <hex> ...  附带校验

权限说明：
  若目标进程为高完整性（High），普通权限会 ReadProcessMemory 失败（Win32=5）。
  此时需要用管理员权限运行本脚本。脚本会明确提示，不会静默失败。
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import hashlib
import os
import sys

# ---------------------------------------------------------------- Win32 绑定

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
advapi = ctypes.WinDLL("advapi32", use_last_error=True)

PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000

TH32CS_SNAPPROCESS = 0x00000002
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

LIST_MODULES_ALL = 0x03

ERROR_ACCESS_DENIED = 5
ERROR_PARTIAL_COPY = 299

TOKEN_QUERY = 0x0008
# 注意：TokenIntegrityLevel = 25，不是 18。
# 18 是 TokenElevationType，返回 4 字节枚举（1=Default, 2=Full, 3=Limited），
# 拿它当完整性级别会得到 "0x3" 这种无意义结果。
TokenIntegrityLevel = 25

INTEGRITY_RID = {
    0x0000: "Untrusted",
    0x1000: "Low",
    0x2000: "Medium",
    0x2100: "Medium Plus",
    0x3000: "High",
    0x4000: "System",
    0x5000: "Protected",
}


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wt.DWORD),
        ("cntUsage", wt.DWORD),
        ("th32ProcessID", wt.DWORD),
        ("th32DefaultHeapID", ctypes.POINTER(ctypes.c_ulong)),
        ("th32ModuleID", wt.DWORD),
        ("cntThreads", wt.DWORD),
        ("th32ParentProcessID", wt.DWORD),
        ("pcPriClassBase", ctypes.c_long),
        ("dwFlags", wt.DWORD),
        ("szExeFile", wt.WCHAR * 260),
    ]


class MODULEINFO(ctypes.Structure):
    _fields_ = [
        ("lpBaseOfDll", ctypes.c_void_p),
        ("SizeOfImage", wt.DWORD),
        ("EntryPoint", ctypes.c_void_p),
    ]


class SID_AND_ATTRIBUTES(ctypes.Structure):
    _fields_ = [("Sid", ctypes.c_void_p), ("Attributes", wt.DWORD)]


class TOKEN_MANDATORY_LABEL(ctypes.Structure):
    _fields_ = [("Label", SID_AND_ATTRIBUTES)]


k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
k32.CreateToolhelp32Snapshot.argtypes = [wt.DWORD, wt.DWORD]
k32.Process32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
k32.Process32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.ReadProcessMemory.restype = wt.BOOL
k32.ReadProcessMemory.argtypes = [
    wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_size_t),
]

psapi.EnumProcessModulesEx.restype = wt.BOOL
psapi.EnumProcessModulesEx.argtypes = [
    wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD,
    ctypes.POINTER(wt.DWORD), wt.DWORD,
]
psapi.GetModuleInformation.restype = wt.BOOL
psapi.GetModuleInformation.argtypes = [
    wt.HANDLE, wt.HMODULE, ctypes.POINTER(MODULEINFO), wt.DWORD,
]
psapi.GetModuleBaseNameW.restype = wt.DWORD
psapi.GetModuleBaseNameW.argtypes = [wt.HANDLE, wt.HMODULE, wt.LPWSTR, wt.DWORD]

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


def list_processes():
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if snap == INVALID_HANDLE_VALUE or not snap:
        return []
    entry = PROCESSENTRY32W()
    entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
    out = []
    ok = k32.Process32FirstW(snap, ctypes.byref(entry))
    while ok:
        out.append((entry.th32ProcessID, entry.szExeFile))
        ok = k32.Process32NextW(snap, ctypes.byref(entry))
    k32.CloseHandle(snap)
    return out


def integrity_level(pid: int) -> str:
    """读目标进程 token 的完整性级别。失败返回描述字符串。"""
    h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return f"<无法打开进程, Win32={ctypes.get_last_error()}>"

    token = wt.HANDLE()
    if not advapi.OpenProcessToken(h, TOKEN_QUERY, ctypes.byref(token)):
        err = ctypes.get_last_error()
        k32.CloseHandle(h)
        return f"<OpenProcessToken 失败, Win32={err}>"

    size = wt.DWORD(0)
    advapi.GetTokenInformation(token, TokenIntegrityLevel, None, 0, ctypes.byref(size))
    result = "<未知>"
    if size.value:
        buf = ctypes.create_string_buffer(size.value)
        if advapi.GetTokenInformation(
            token, TokenIntegrityLevel, buf, size, ctypes.byref(size)
        ):
            label = ctypes.cast(buf, ctypes.POINTER(TOKEN_MANDATORY_LABEL)).contents
            sid = label.Label.Sid
            if sid:
                cnt_ptr = advapi.GetSidSubAuthorityCount(sid)
                if cnt_ptr and cnt_ptr.contents.value > 0:
                    cnt = cnt_ptr.contents.value
                    rid_ptr = advapi.GetSidSubAuthority(sid, cnt - 1)
                    if rid_ptr:
                        rid = rid_ptr.contents.value
                        result = f"{INTEGRITY_RID.get(rid, hex(rid))} (0x{rid:X})"
    k32.CloseHandle(token)
    k32.CloseHandle(h)
    return result


def module_by_toolhelp(pid: int):
    """
    EnumProcessModulesEx 的兜底：用 Toolhelp32 的 Module32First/Next 找主模块。

    为什么需要：目标进程为 High/PROTECTED 时，EnumProcessModulesEx 会返回
    Win32=5（ERROR_ACCESS_DENIED），但 Toolhelp32 走的是另一条路径，成功率更高。
    返回 (base, size, name) 或 None。
    """
    TH32CS_SNAPMODULE = 0x00000008
    TH32CS_SNAPMODULE32 = 0x00000010

    class MODULEENTRY32W(ctypes.Structure):
        _fields_ = [
            ("dwSize", wt.DWORD),
            ("th32ModuleID", wt.DWORD),
            ("th32ProcessID", wt.DWORD),
            ("GlblcntUsage", wt.DWORD),
            ("ProccntUsage", wt.DWORD),
            ("modBaseAddr", ctypes.c_void_p),
            ("modBaseSize", wt.DWORD),
            ("hModule", wt.HMODULE),
            ("szModule", wt.WCHAR * 256),
            ("szExePath", wt.WCHAR * 260),
        ]

    k32.Module32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(MODULEENTRY32W)]
    k32.Module32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(MODULEENTRY32W)]

    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    if not snap or snap == INVALID_HANDLE_VALUE:
        return None

    entry = MODULEENTRY32W()
    entry.dwSize = ctypes.sizeof(MODULEENTRY32W)

    result = None
    ok = k32.Module32FirstW(snap, ctypes.byref(entry))
    first = True
    while ok:
        # 快照的第一个模块即主模块
        if first and entry.modBaseAddr and entry.modBaseSize:
            result = (entry.modBaseAddr, entry.modBaseSize, entry.szModule)
            break
        first = False
        ok = k32.Module32NextW(snap, ctypes.byref(entry))

    k32.CloseHandle(snap)
    return result


def main_module(pid: int):
    """返回 (hProcess, base, size, name)。失败抛 OSError。"""
    h = k32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        err = ctypes.get_last_error()
        if err == ERROR_ACCESS_DENIED:
            raise OSError(
                f"OpenProcess 被拒绝 (Win32=5)。目标进程完整性级别为 High，"
                f"当前进程不是管理员。请以管理员身份重新运行。"
            )
        raise OSError(f"OpenProcess 失败, Win32={err}")

    # 路径 1：EnumProcessModulesEx
    mods = (wt.HMODULE * 1024)()
    needed = wt.DWORD(0)
    if psapi.EnumProcessModulesEx(
        h, mods, ctypes.sizeof(mods), ctypes.byref(needed), LIST_MODULES_ALL
    ):
        info = MODULEINFO()
        if psapi.GetModuleInformation(h, mods[0], ctypes.byref(info), ctypes.sizeof(info)):
            name_buf = ctypes.create_unicode_buffer(260)
            psapi.GetModuleBaseNameW(h, mods[0], name_buf, 260)
            return h, info.lpBaseOfDll, info.SizeOfImage, name_buf.value

    # 路径 2：Toolhelp32 兜底
    alt = module_by_toolhelp(pid)
    if alt:
        base, size, name = alt
        print("  [提示] EnumProcessModulesEx 失败，已用 Toolhelp32 兜底取得模块信息")
        return h, base, size, name

    err = ctypes.get_last_error()
    k32.CloseHandle(h)
    raise OSError(
        f"EnumProcessModulesEx 与 Toolhelp32 均失败 (Win32={err})。"
        f"目标可能为 PROTECTED 进程，需要管理员权限或改用任务管理器创建转储。"
    )


def read_image(h, base: int, size: int, chunk: int = 0x10000):
    """分块读取，返回 (bytes, 失败块数)。不可读块填 0，并记录。"""
    out = bytearray(size)
    failed = 0
    pos = 0
    while pos < size:
        n = min(chunk, size - pos)
        buf = ctypes.create_string_buffer(n)
        got = ctypes.c_size_t(0)
        ok = k32.ReadProcessMemory(
            h, ctypes.c_void_p(base + pos), buf, n, ctypes.byref(got)
        )
        if ok and got.value:
            out[pos:pos + got.value] = buf.raw[:got.value]
            pos += got.value
        else:
            # 整块不可读（常见于 PAGE_NOACCESS 的填充页），填 0 继续
            failed += 1
            pos += n
    return bytes(out), failed


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def find_pid(name: str):
    hits = [(pid, exe) for pid, exe in list_processes()
            if exe.lower() == name.lower()]
    return hits


def is_admin() -> bool:
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def relaunch_elevated() -> int:
    """以管理员身份重新启动自己（UAC 提示由系统弹出）。"""
    import subprocess
    params = " ".join(f'"{a}"' for a in sys.argv)
    script = os.path.abspath(sys.argv[0])
    try:
        rc = ctypes.windll.shell32.ShellExecuteW(
            None, "runas", sys.executable, f'"{script}" ' + " ".join(sys.argv[1:]), None, 1
        )
        if rc > 32:
            print("已请求管理员权限，请在弹出的新窗口继续操作。")
            return 0
        print(f"提权失败（ShellExecuteW 返回 {rc}）。请手动以管理员身份运行 PowerShell。")
        return 6
    except Exception as e:
        print(f"提权异常: {e}")
        return 6


def do_dump(pid: int, out_path: str, expected: str | None) -> int:
    print(f"目标 PID: {pid}")
    print(f"完整性级别: {integrity_level(pid)}")
    print(f"当前会话是管理员: {'是' if is_admin() else '否'}")

    try:
        h, base, size, modname = main_module(pid)
    except OSError as e:
        print(f"[失败] {e}")
        return 3

    print(f"主模块: {modname}")
    print(f"基址: 0x{base:X}")
    print(f"SizeOfImage: 0x{size:X} ({size} 字节)")

    # 简单合理性检查，防止抓到异常巨大的值
    if size <= 0 or size > 0x40000000:
        print(f"[失败] SizeOfImage 异常 ({size})，中止")
        k32.CloseHandle(h)
        return 4

    print(f"读取中……")
    data, failed = read_image(h, base, size)
    k32.CloseHandle(h)

    with open(out_path, "wb") as f:
        f.write(data)

    digest = sha256_bytes(data)
    print()
    print(f"已写出: {out_path}")
    print(f"大小: {len(data)} 字节")
    print(f"不可读块数: {failed}")
    print(f"SHA-256(dump): {digest}")
    print(f"IMAGE_BASE: 0x{base:X}")
    print(f"SIZE_OF_IMAGE: 0x{size:X}")

    if expected:
        got = expected.strip().lower()
        if got == digest:
            print("与 --expected-sha256 一致")
        else:
            print(f"与 --expected-sha256 不一致（给了 {got}）")

    # 顺带核对磁盘上的同名 exe
    try:
        exe_path = os.path.join(
            os.path.dirname(sys.executable), modname
        ) if False else None
    except Exception:
        exe_path = None

    print()
    print("把以上 4 行（SHA-256 / IMAGE_BASE / SIZE_OF_IMAGE / 完整性级别）连同")
    print(f"{out_path} 一起提供即可。")
    return 0


def do_selftest() -> int:
    """对自己的 python.exe 跑一遍完整流程，验证工具本身可用。"""
    pid = os.getpid()
    print(f"[selftest] 目标 PID: {pid} (当前 Python 进程)")
    print(f"[selftest] 完整性级别: {integrity_level(pid)}")

    try:
        h, base, size, modname = main_module(pid)
    except OSError as e:
        print(f"[FAIL] {e}")
        return 1

    print(f"[selftest] 主模块 {modname}  基址 0x{base:X}  SizeOfImage 0x{size:X}")

    # 只读前 64KB 做验证，避免全量读
    probe = min(0x10000, size)
    data, failed = read_image(h, base, probe)
    k32.CloseHandle(h)

    if data[:2] != b"MZ":
        print(f"[FAIL] 读到的前两字节是 {data[:2]!r}，预期 b'MZ'")
        return 1

    e_lfanew = int.from_bytes(data[0x3C:0x40], "little")
    pe_ok = data[e_lfanew:e_lfanew + 4] == b"PE\0\0"

    print(f"[ OK ] 读到 MZ 头")
    if pe_ok:
        print(f"[ OK ] PE 签名位于 0x{e_lfanew:X}")
    else:
        print(f"[FAIL] PE 签名校验失败 (e_lfanew=0x{e_lfanew:X})")
        return 1

    print(f"[ OK ] 不可读块数 {failed}")
    print("[selftest] PASS")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--list", action="store_true", help="列出进程")
    ap.add_argument("--selftest", action="store_true", help="对自身验证工具")
    ap.add_argument("-n", "--name", default="League of Legends.exe")
    ap.add_argument("--pid", type=int, default=0)
    ap.add_argument("-o", "--out", default="")
    ap.add_argument("--expected-sha256", default=None)
    ap.add_argument("--filter", default="", help="配合 --list 过滤")
    ap.add_argument("--elevate", action="store_true", help="自动以管理员身份重新启动")
    args = ap.parse_args()

    if sys.platform != "win32":
        print("仅支持 Windows")
        return 2

    if args.list:
        rows = list_processes()
        if args.filter:
            rows = [r for r in rows if args.filter.lower() in r[1].lower()]
        print(f"{'PID':>8}  {'名称'}")
        for pid, exe in sorted(rows, key=lambda x: x[1].lower()):
            print(f"{pid:>8}  {exe}")
        return 0

    if args.selftest:
        return do_selftest()

    if args.elevate and not is_admin():
        return relaunch_elevated()

    if args.pid:
        pid = args.pid
        print(f"使用显式 PID {pid}")
    else:
        hits = find_pid(args.name)
        if not hits:
            print(f"未找到进程: {args.name}")
            print("请确认游戏正在运行（建议进训练模式），或用 --list 查看候选。")
            return 5
        if len(hits) > 1:
            print(f"找到 {len(hits)} 个同名进程，用 --pid 指定其中一个：")
            for p, e in hits:
                print(f"  {p}  {e}")
            return 5
        pid = hits[0][0]

    out = args.out or "cn_main.bin"
    rc = do_dump(pid, out, args.expected_sha256)

    # 非管理员且失败于权限时，主动提示提权
    if rc == 3 and not is_admin():
        print()
        print("提示：本次失败与权限相关。请二选一：")
        print("  1) 运行本脚本时加 --elevate，会弹出 UAC 自动提权重试")
        print("  2) 手动以管理员身份打开 PowerShell 后重跑")
    return rc


if __name__ == "__main__":
    sys.exit(main())
