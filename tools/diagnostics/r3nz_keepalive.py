#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""r3nz_keepalive.py -- 让 hid.dll 被客户端删掉之后能自动放回。

## 为什么需要它

国服 WeGame / Riot Client 有"验证文件完整性 -> 修复"的机制。Game\\hid.dll
不在官方文件清单里，被判定为多余文件时会被删除或被官方版本覆盖。
GitHub issue #1 报告的就是这个现象。

用户态无法在不破坏客户端更新的前提下阻止删除（根因见 docs/38：
NTFS 允许通过**父目录的 FILE_DELETE_CHILD** 删除文件，单文件 ACL 挡不住；
而给游戏目录本身加 DENY 会让客户端修复/更新全面失败）。
能做的是：**发现没了就立刻放回去**。

## 本版（v1.2.0 起）改了什么

issue #1 的用户反馈把场景说清楚了：**"启动游戏就自动删"**，不是"手动点修复"。
旧版每 5 秒轮询一次，并且一旦检测到游戏进程在跑就跳过整轮 —— 于是
删除发生在启动瞬间时，它必然错过，用户看到的就是"永远修不好"。

三处改动，针对的就是这一点：

  1. **事件驱动**：用 ReadDirectoryChangesW 监听 Game 目录，
     删除发生到重建完成通常在 50ms 内（旧版最坏 5s）。
  2. **启动瞬间不再跳过**：文件"不存在"时立即重建，不管游戏是否在跑。
     旧的"游戏在跑就别动"是过度保护 —— 文件不存在时没有句柄可争用，
     写不进去只可能是权限问题，跳过只会白白错过启动窗口。
  3. **原子重建**：先写 hid.dll.r3nz.tmp 再 os.rename 到目标。
     加载器要么看到完整文件，要么看不到，绝不会把一个半写文件映射进游戏进程
     （那种情况会直接崩在 CRT 初始化之前，且极难归因）。
     os.rename 在 Windows 上目标存在即失败，因此**天然不会覆盖**别人放的文件。

## 用法

  # 一次性检查（不改动任何东西）
  python tools\\diagnostics\\r3nz_keepalive.py --check

  # 常驻守护（事件驱动；Ctrl+C 退出）
  python tools\\diagnostics\\r3nz_keepalive.py --watch

  # 只放回一次，用于"启动游戏前先确认在位"
  python tools\\diagnostics\\r3nz_keepalive.py --once

  # 生成可直接贴到 issue 的证据
  python tools\\diagnostics\\r3nz_keepalive.py --diagnose

  # 指定游戏目录与源文件
  python tools\\diagnostics\\r3nz_keepalive.py --watch --gamedir "D:\\...\\Game" --src artifacts\\proxy\\hid.dll

## 安全约束（每一条都写在代码里）

  * **不覆盖官方文件**：只有目标"不存在"时才写。若目标存在但哈希既不是我们的、
    也不是 System32 的，说明客户端放回了它自己的版本，**不动它**，只报警。
  * **只操作一个已知路径**：不做递归、不做通配、不碰其它文件。
  * **不做提权**：需要管理员权限时只报错并说明，绝不自行提权。
  * 默认只 `--check`，要写入必须显式 `--watch` / `--once`。

## 退出码

  0 = 文件在位且哈希正确
  1 = 文件缺失（--check 模式下）
  2 = 文件存在但哈希不符（被替换成了别的东西）
  3 = 找不到游戏目录 / 源文件
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import hashlib
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

TARGET_NAME = "hid.dll"
TMP_NAME = TARGET_NAME + ".r3nz.tmp"
GAME_PROCESS = "League of Legends.exe"

# 客户端自己的 hid.dll（System32）绝不能被我们覆盖；同时用来识别
# "这个位置本来就该有一份官方文件"。
SYSTEM_HID = Path(os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "hid.dll"))

# ---------------------------------------------------------------- Win32

k32 = ctypes.WinDLL("kernel32", use_last_error=True)

FILE_LIST_DIRECTORY = 0x0001
FILE_SHARE_READ = 0x00000001
FILE_SHARE_WRITE = 0x00000002
FILE_SHARE_DELETE = 0x00000004
OPEN_EXISTING = 3
FILE_FLAG_BACKUP_SEMANTICS = 0x02000000
FILE_NOTIFY_CHANGE_FILE_NAME = 0x00000001
FILE_NOTIFY_CHANGE_SIZE = 0x00000008
FILE_NOTIFY_CHANGE_LAST_WRITE = 0x00000010
INFINITE = 0xFFFFFFFF
WAIT_OBJECT_0 = 0

ACTION_NAMES = {
    1: "ADDED", 2: "REMOVED", 3: "MODIFIED",
    4: "RENAMED_OLD", 5: "RENAMED_NEW",
}
DELETE_LIKE = {2, 4}   # REMOVED / RENAMED_OLD：文件已经不在了


class OVERLAPPED(ctypes.Structure):
    _fields_ = [
        ("Internal", ctypes.c_void_p),
        ("InternalHigh", ctypes.c_void_p),
        ("Offset", wt.DWORD),
        ("OffsetHigh", wt.DWORD),
        ("hEvent", wt.HANDLE),
    ]


k32.CreateFileW.restype = wt.HANDLE
k32.CreateFileW.argtypes = [wt.LPCWSTR, wt.DWORD, wt.DWORD, ctypes.c_void_p,
                            wt.DWORD, wt.DWORD, wt.HANDLE]
k32.ReadDirectoryChangesW.restype = wt.BOOL
k32.ReadDirectoryChangesW.argtypes = [wt.HANDLE, ctypes.c_void_p, wt.DWORD, wt.BOOL,
                                      wt.DWORD, ctypes.POINTER(wt.DWORD),
                                      ctypes.POINTER(OVERLAPPED), ctypes.c_void_p]
k32.CreateEventW.restype = wt.HANDLE
k32.CreateEventW.argtypes = [ctypes.c_void_p, wt.BOOL, wt.BOOL, wt.LPCWSTR]
k32.WaitForSingleObject.restype = wt.DWORD
k32.WaitForSingleObject.argtypes = [wt.HANDLE, wt.DWORD]
k32.GetOverlappedResult.restype = wt.BOOL
k32.GetOverlappedResult.argtypes = [wt.HANDLE, ctypes.POINTER(OVERLAPPED),
                                    ctypes.POINTER(wt.DWORD), wt.BOOL]
k32.CancelIoEx.restype = wt.BOOL
k32.CancelIoEx.argtypes = [wt.HANDLE, ctypes.POINTER(OVERLAPPED)]
k32.CloseHandle.restype = wt.BOOL
k32.CloseHandle.argtypes = [wt.HANDLE]


class DirWatcher:
    """监听一个目录，只关心某个文件名的变化事件。

    为什么要异步 + OVERLAPPED 而不是定时 stat：
    启动器的"预检删除 -> 拉起游戏"是连续动作，窗口可能只有 100ms 量级。
    轮询没有胜算，事件才有。
    """

    def __init__(self, directory: Path, filename: str):
        self.directory = directory
        self.filename = filename.lower()
        self.handle = k32.CreateFileW(
            str(directory),
            FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            None,
            OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS,
            None,
        )
        if self.handle in (None, wt.HANDLE(-1).value):
            raise OSError(ctypes.get_last_error(), "CreateFileW on %s failed" % directory)
        self.event = k32.CreateEventW(None, True, False, None)
        if not self.event:
            raise OSError(ctypes.get_last_error(), "CreateEventW failed")
        self.buf = ctypes.create_string_buffer(1 << 16)
        self.ov = OVERLAPPED()
        self.ov.hEvent = self.event

    def _arm(self) -> bool:
        return bool(k32.ReadDirectoryChangesW(
            self.handle, self.buf, len(self.buf), False,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
            None, ctypes.byref(self.ov), None,
        ))

    def wait(self, timeout_s: float):
        """返回 [(action_name, filename)]；超时返回 []。"""
        if not self._arm():
            raise OSError(ctypes.get_last_error(), "ReadDirectoryChangesW failed")
        ms = INFINITE if timeout_s is None else int(max(0.0, timeout_s) * 1000)
        rc = k32.WaitForSingleObject(self.event, ms)
        if rc != WAIT_OBJECT_0:
            k32.CancelIoEx(self.handle, ctypes.byref(self.ov))
            k32.WaitForSingleObject(self.event, 2000)
            return []
        got = wt.DWORD(0)
        if not k32.GetOverlappedResult(self.handle, ctypes.byref(self.ov), ctypes.byref(got), False):
            return []
        return [e for e in self._parse(got.value) if e[1].lower() == self.filename]

    def _parse(self, nbytes: int):
        raw = self.buf.raw
        off = 0
        while off + 12 <= nbytes:
            next_off = int.from_bytes(raw[off:off + 4], "little")
            action = int.from_bytes(raw[off + 4:off + 8], "little")
            name_len = int.from_bytes(raw[off + 8:off + 12], "little")
            name = raw[off + 12:off + 12 + name_len].decode("utf-16-le", "replace")
            yield ACTION_NAMES.get(action, "ACTION_%d" % action), name
            if next_off == 0:
                break
            off += next_off

    def close(self):
        try:
            k32.CancelIoEx(self.handle, ctypes.byref(self.ov))
        except Exception:
            pass
        for h in (self.event, self.handle):
            if h:
                k32.CloseHandle(h)
        self.handle = self.event = None


# ---------------------------------------------------------------- 文件状态


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest().upper()


def find_game_dir() -> Path | None:
    """按可靠性从高到低找游戏目录。"""
    # 1) 从正在运行的进程（最可靠，但游戏可能没开）
    try:
        out = subprocess.run(
            ["powershell", "-NoProfile", "-Command",
             "(Get-Process -Name 'League of Legends' -ErrorAction SilentlyContinue "
             "| Select-Object -First 1).Path"],
            capture_output=True, text=True, timeout=20, encoding="utf-8",
            errors="replace",
        ).stdout.strip()
        if out and Path(out).exists():
            return Path(out).parent
    except Exception:
        pass

    # 2) 从已知安装根扫描
    for root in (r"D:\Game", r"C:\Program Files", r"D:\Program Files",
                 r"E:\Game", r"F:\Game"):
        p = Path(root)
        if not p.exists():
            continue
        try:
            for exe in p.rglob("League of Legends.exe"):
                return exe.parent
        except OSError:
            continue
    return None


def game_running() -> bool:
    try:
        out = subprocess.run(
            ["tasklist", "/fi", "imagename eq " + GAME_PROCESS],
            capture_output=True, text=True, timeout=15,
            encoding="utf-8", errors="replace",
        ).stdout.lower()
        return GAME_PROCESS.lower() in out
    except Exception:
        # 判断不了就当没在跑：本工具对"在跑"的唯一动作是加一句提示，
        # 误判成没跑不会造成任何写入错误，误判成在跑反而会错过重建。
        return False


def status(dst: Path, src_hash: str) -> tuple[int, str]:
    if not dst.exists():
        return 1, "absent"
    try:
        cur = sha256(dst)
    except OSError as e:
        return 3, "unreadable: %s" % e
    if cur == src_hash:
        return 0, "ours"
    return 2, "foreign (sha256=%s...)" % cur[:16]


def atomic_restore(dst: Path, src: Path) -> tuple[bool, str]:
    """把 src 原子地放到 dst。目标已存在则**失败**，绝不覆盖。

    返回 (ok, detail)。detail 用于把失败原因说清楚，而不是只给一个 False。
    """
    tmp = dst.parent / TMP_NAME
    try:
        if tmp.exists():
            tmp.unlink()
    except OSError:
        pass

    try:
        shutil.copy2(src, tmp)
    except OSError as e:
        # 半写的暂存文件必须清掉：留在游戏目录里会被客户端当成"多余文件"，
        # 也会让下一次重建看到脏状态。
        _cleanup(tmp)
        return False, "staging copy failed: %s" % e

    try:
        # Windows 上 os.rename 在目标已存在时抛 FileExistsError —— 正是要的行为。
        os.rename(tmp, dst)
        return True, "renamed into place"
    except FileExistsError:
        _cleanup(tmp)
        return False, "target appeared during rebuild; left untouched"
    except PermissionError as e:
        # Python 把 ERROR_SHARING_VIOLATION(32) 也映射成 PermissionError，
        # 所以必须先看 winerror 再决定措辞，否则"正被加载"会被误报成"权限不足"。
        _cleanup(tmp)
        win32 = getattr(e, "winerror", None)
        if win32 == 32:  # ERROR_SHARING_VIOLATION
            return False, "target is held open by a process (likely being loaded right now)"
        if win32 == 5:   # ERROR_ACCESS_DENIED
            return False, "access denied (需要管理员权限才能写游戏目录)"
        return False, "permission denied: %s%s" % (e, " (win32=%s)" % win32 if win32 else "")
    except OSError as e:
        _cleanup(tmp)
        win32 = getattr(e, "winerror", None)
        if win32 == 32:  # ERROR_SHARING_VIOLATION
            return False, "target is held open by a process (likely being loaded right now)"
        return False, "rename failed: %s%s" % (e, " (win32=%s)" % win32 if win32 else "")


def _cleanup(p: Path):
    try:
        if p.exists():
            p.unlink()
    except OSError:
        pass


def try_restore(dst: Path, src: Path, src_hash: str, quiet: bool) -> tuple[bool, str]:
    """只在安全时放回。返回 (是否写入成功, 说明)。"""
    code, why = status(dst, src_hash)

    if code == 0:
        return False, "already ours"

    if code == 2:
        # 目标存在但内容是别的东西。最可能是客户端放回了自己的 hid.dll。
        # 覆盖它等于篡改官方文件 —— 绝不做。
        if not quiet:
            print("  [SKIP] 目标位置是另一份文件（%s），不覆盖。" % why)
            print("         如确认要替换，请先手动删除该文件再运行。")
        return False, "foreign, skipped"

    if code == 3:
        if not quiet:
            print("  [SKIP] 目标不可读（可能正被占用）：%s" % why)
        return False, "unreadable"

    # code == 1：文件不存在。这是唯一允许写入的情形。
    ok, detail = atomic_restore(dst, src)
    if ok:
        good = status(dst, src_hash)[0] == 0
        if not quiet:
            print("  [%s] 已放回 %s (%d bytes) -- %s"
                  % ("OK" if good else "FAIL", dst, src.stat().st_size, detail))
        return good, detail

    if not quiet:
        print("  [FAIL] 放回失败：%s" % detail)
    return False, detail


# ---------------------------------------------------------------- 诊断


def diagnose(dst: Path, src: Path) -> int:
    """输出一份可以直接贴进 issue 的证据块。

    为什么要这个：docs/35 的回复草稿要求用户提供"删除还是覆盖"的证据，
    但用户没有手段自己取证。把取证做进工具里，issue 才能闭环。
    """
    print("=== R3nzSkin keepalive diagnose ===")
    print("time        : %s" % time.strftime("%Y-%m-%d %H:%M:%S"))
    print("python      : %s" % sys.version.split()[0])
    print()

    print("--- source ---")
    print("path        : %s" % src.resolve())
    if src.exists():
        st = src.stat()
        print("size        : %d" % st.st_size)
        print("sha256      : %s" % sha256(src))
        print("mtime       : %s" % time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)))
    else:
        print("MISSING")
    print()

    print("--- target ---")
    print("path        : %s" % dst)
    if not dst.exists():
        print("state       : ABSENT  <-- 文件不在")
    else:
        st = dst.stat()
        cur = sha256(dst)
        print("state       : PRESENT")
        print("size        : %d" % st.st_size)
        print("sha256      : %s" % cur)
        print("mtime       : %s" % time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)))
        if src.exists() and cur == sha256(src):
            print("verdict     : OURS (与我们构建的产物一致)")
        elif SYSTEM_HID.exists() and cur == sha256(SYSTEM_HID):
            print("verdict     : OFFICIAL (与 System32\\hid.dll 一致)")
            print("              说明客户端不是删除，而是用官方版本覆盖了它。")
        else:
            print("verdict     : UNKNOWN (既不是我们的，也不是 System32 的)")
    print()

    print("--- system hid.dll ---")
    if SYSTEM_HID.exists():
        st = SYSTEM_HID.stat()
        print("%s  %d bytes  sha256=%s" % (SYSTEM_HID, st.st_size, sha256(SYSTEM_HID)[:32] + "..."))
    print()

    print("--- process ---")
    running = game_running()
    print("League of Legends.exe running : %s" % running)
    try:
        out = subprocess.run(
            ["powershell", "-NoProfile", "-Command",
             "Get-Process -Name 'League of Legends' -ErrorAction SilentlyContinue | "
             "Select-Object -First 1 -ExpandProperty StartTime"],
            capture_output=True, text=True, timeout=15, encoding="utf-8", errors="replace",
        ).stdout.strip()
        if out:
            print("start time                   : %s" % out)
    except Exception:
        pass
    print("current user                 : %s" % os.environ.get("USERNAME", "?"))
    try:
        admin = subprocess.run(
            ["powershell", "-NoProfile", "-Command",
             "([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent())"
             ".IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)"],
            capture_output=True, text=True, timeout=20, encoding="utf-8", errors="replace",
        ).stdout.strip()
        print("elevated                     : %s" % admin)
    except Exception:
        pass
    print()

    print("--- writability ---")
    probe = dst.parent / (TARGET_NAME + ".write_probe")
    try:
        probe.write_bytes(b"r3nz")
        probe.unlink()
        print("write test in Game dir       : OK")
    except OSError as e:
        print("write test in Game dir       : FAILED (%s)" % e)
        print("                              放回需要写权限，请以管理员身份运行。")
    print()

    code, why = status(dst, sha256(src) if src.exists() else "")
    print("--- summary ---")
    print("status code : %d (%s)" % (code, why))
    print()
    print("把以上内容整段贴到 issue 里即可。")
    return 0


# ---------------------------------------------------------------- main


def main() -> int:
    ap = argparse.ArgumentParser(description="Keep the R3nzSkin proxy hid.dll in place.")
    ap.add_argument("--check", action="store_true", help="只检查，不写入（默认）")
    ap.add_argument("--once", action="store_true", help="检查并尝试放回一次")
    ap.add_argument("--watch", action="store_true", help="常驻守护（事件驱动）")
    ap.add_argument("--diagnose", action="store_true", help="打印可贴到 issue 的取证信息")
    ap.add_argument("--interval", type=float, default=0.2,
                    help="事件之外的兜底轮询间隔秒数（默认 0.2）")
    ap.add_argument("--gamedir", help="游戏 Game 目录（默认自动探测）")
    ap.add_argument("--src", default="artifacts/proxy/hid.dll", help="要放回的源文件")
    ap.add_argument("--log", help="把每次重建追加写入该文件")
    ap.add_argument("--quiet", action="store_true", help="减少输出")
    args = ap.parse_args()

    if not (args.check or args.once or args.watch or args.diagnose):
        args.check = True

    src = Path(args.src)
    if not src.exists():
        print("[FAIL] 源文件不存在: %s" % src.resolve())
        print("       先构建：cmd /c \"tools\\proxy\\build_proxy_full.bat\"")
        return 3

    gamedir = Path(args.gamedir) if args.gamedir else find_game_dir()
    if not gamedir or not gamedir.exists():
        print("[FAIL] 找不到游戏目录。用 --gamedir 指定，例如：")
        print(r'       --gamedir "D:\Game\weGameApps\英雄联盟\Game"')
        return 3

    dst = gamedir / TARGET_NAME
    src_hash = sha256(src)

    if args.diagnose:
        return diagnose(dst, src)

    print("source : %s" % src.resolve())
    print("        %d bytes  %s..." % (src.stat().st_size, src_hash[:16]))
    print("target : %s" % dst)
    print("系统 hid.dll: %s  (绝不会被覆盖)" % SYSTEM_HID)
    print()

    if dst.exists() and SYSTEM_HID.exists():
        try:
            if sha256(dst) == sha256(SYSTEM_HID):
                print("[WARN] 目标文件与 System32\\hid.dll 完全相同 ——")
                print("       这通常意味着游戏目录里本来就有一份官方 hid.dll，")
                print("       覆盖它会篡改官方文件。本工具不会动它。")
                print()
        except OSError:
            pass

    if args.check:
        code, why = status(dst, src_hash)
        label = {0: "INSTALLED (ours)", 1: "ABSENT", 2: "REPLACED", 3: "UNREADABLE"}[code]
        print("[%s] %s" % (label, why))
        if code == 1:
            print()
            print("放回方法：")
            print("  python %s --once" % Path(__file__).name)
        return code

    if args.once:
        wrote, _ = try_restore(dst, src, src_hash, args.quiet)
        return 0 if (wrote or status(dst, src_hash)[0] == 0) else 1

    # ---- --watch：事件驱动 ----
    logf = None
    if args.log:
        logf = open(args.log, "a", encoding="utf-8")

    def emit(line: str):
        ts = time.strftime("%H:%M:%S")
        print("  %s  %s" % (ts, line))
        if logf:
            logf.write("%s %s  %s\n" % (time.strftime("%Y-%m-%d"), ts, line))
            logf.flush()

    print("守护中（事件驱动，兜底轮询 %.2fs）。Ctrl+C 退出。")
    print("提示：客户端「修复 / 验证完整性」或启动时预检都会触发删除，本工具会立即放回。")
    print()

    try:
        watcher = DirWatcher(gamedir, TARGET_NAME)
    except OSError as e:
        print("[WARN] 事件监听不可用（%s），退回纯轮询。" % e)
        watcher = None

    last = None
    restores = 0
    try:
        # 启动时先对齐一次：如果开局就缺，立刻补
        code, why = status(dst, src_hash)
        emit("state=%s" % why)
        last = code
        if code == 1:
            ok, detail = try_restore(dst, src, src_hash, args.quiet)
            if ok:
                restores += 1
                emit("rebuilt after start (absent at launch)")

        while True:
            events = []
            if watcher:
                try:
                    events = watcher.wait(max(0.2, args.interval))
                except OSError as e:
                    emit("watcher error: %s; falling back to polling" % e)
                    watcher.close()
                    watcher = None

            code, why = status(dst, src_hash)
            if code != last:
                emit("state=%s%s" % (why, ("  [%s]" % ",".join(a for a, _ in events)) if events else ""))
                last = code

            if code == 1:
                ok, detail = try_restore(dst, src, src_hash, args.quiet)
                if ok:
                    restores += 1
                    emit("RESTORED (%s) total=%d" % (detail, restores))
                    if game_running():
                        emit("注意：游戏进程已在运行 —— 本次启动可能已错过加载窗口，"
                             "退出重进一局可让新放的 DLL 生效。")
                else:
                    emit("restore failed: %s" % detail)

            if not watcher:
                time.sleep(max(0.05, args.interval))
    except KeyboardInterrupt:
        print("\n已停止。本次共放回 %d 次。" % restores)
        return 0
    finally:
        if watcher:
            watcher.close()
        if logf:
            logf.close()


if __name__ == "__main__":
    sys.exit(main())
