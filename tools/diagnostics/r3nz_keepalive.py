#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""r3nz_keepalive.py -- 让 hid.dll 被客户端修复流程删掉之后能自动放回。

## 为什么需要它

国服 WeGame / Riot Client 有"验证文件完整性 -> 修复"的机制。Game\\hid.dll
不在官方文件清单里，被判定为多余文件时会被删除或被官方版本覆盖。
GitHub issue #1 报告的就是这个现象。

用户态无法阻止客户端删除文件（要驱动级文件保护，是另一个量级的工程，
而且会显著提高被反作弊关注的概率）。能做的是：**发现没了就放回去**。

## 用法

  # 一次性检查（不改动任何东西）
  python tools\\diagnostics\\r3nz_keepalive.py --check

  # 常驻守护：每 5 秒检查，发现缺失/哈希不符就放回
  python tools\\diagnostics\\r3nz_keepalive.py --watch

  # 指定游戏目录与源文件
  python tools\\diagnostics\\r3nz_keepalive.py --watch --gamedir "D:\\...\\Game" --src artifacts\\proxy\\hid.dll

## 安全约束（每一条都写在代码里）

  * **不覆盖官方文件**：只有目标文件"不存在"或"哈希等于我们的构建产物"时才写。
    若目标存在但哈希既不是我们的、也不为空，说明客户端放回了它自己的版本，
    **不动它**，只报警。绝不能把游戏自己的 hid.dll 覆盖掉。
  * **游戏运行时不动手**：进程占用会导致写入失败或半写文件。检测到
    League of Legends.exe 在跑就跳过本轮。
  * **只操作一个已知路径**：不做递归、不做通配、不碰其它文件。
  * 默认只 `--check`，要写入必须显式 `--watch` 或 `--once`。

## 退出码

  0 = 文件在位且哈希正确
  1 = 文件缺失（--check 模式下）
  2 = 文件存在但哈希不符（被替换成了别的东西）
  3 = 找不到游戏目录 / 源文件
"""

from __future__ import annotations

import argparse
import hashlib
import shutil
import subprocess
import sys
import time
from pathlib import Path

TARGET_NAME = "hid.dll"
GAME_PROCESS = "League of Legends.exe"

# 客户端自己的 hid.dll（System32）绝不能被我们覆盖；同时用来判断
# "目标文件是不是我们的构建产物"。
SYSTEM_HID = Path(r"C:\Windows\System32\hid.dll")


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
            ["tasklist", "/fi", f"imagename eq {GAME_PROCESS}"],
            capture_output=True, text=True, timeout=15,
            encoding="utf-8", errors="replace",
        ).stdout.lower()
        return GAME_PROCESS.lower() in out
    except Exception:
        # 判断不了就当在跑：宁可这一轮不动手。
        return True


def status(dst: Path, src_hash: str) -> tuple[int, str]:
    if not dst.exists():
        return 1, "absent"
    try:
        cur = sha256(dst)
    except OSError as e:
        return 3, f"unreadable: {e}"
    if cur == src_hash:
        return 0, "ours"
    return 2, f"foreign (sha256={cur[:16]}...)"


def try_restore(dst: Path, src: Path, src_hash: str, quiet: bool) -> bool:
    """只在安全时放回。返回是否写入了文件。"""
    code, why = status(dst, src_hash)

    if code == 0:
        return False                      # 已是我们的，什么都不做

    if code == 2:
        # 目标存在但内容是别的东西。最可能是客户端放回了自己的 hid.dll。
        # 覆盖它等于篡改官方文件 —— 绝不做。
        if not quiet:
            print(f"  [SKIP] target holds a different file ({why}). Not overwriting.")
            print(f"         如果确认要替换，请手动删除 {dst} 后再运行。")
        return False

    if game_running():
        if not quiet:
            print("  [SKIP] game is running; will not touch files under it.")
        return False

    try:
        shutil.copy2(src, dst)
    except OSError as e:
        if not quiet:
            print(f"  [FAIL] copy failed: {e}")
            print("         需要管理员权限，或以管理员身份重新运行。")
        return False

    ok = status(dst, src_hash)[0] == 0
    if not quiet:
        print(f"  [{'OK' if ok else 'FAIL'}] restored {dst} ({src.stat().st_size} bytes)")
    return ok


def main() -> int:
    ap = argparse.ArgumentParser(description="Keep the R3nzSkin proxy hid.dll in place.")
    ap.add_argument("--check", action="store_true", help="只检查，不写入（默认）")
    ap.add_argument("--once", action="store_true", help="检查并尝试放回一次")
    ap.add_argument("--watch", action="store_true", help="常驻守护，周期性检查")
    ap.add_argument("--interval", type=float, default=5.0, help="守护间隔秒数（默认 5）")
    ap.add_argument("--gamedir", help="游戏 Game 目录（默认自动探测）")
    ap.add_argument("--src", default="artifacts/proxy/hid.dll", help="要放回的源文件")
    ap.add_argument("--quiet", action="store_true", help="减少输出")
    args = ap.parse_args()

    if not (args.check or args.once or args.watch):
        args.check = True

    src = Path(args.src)
    if not src.exists():
        print(f"[FAIL] source not found: {src.resolve()}")
        print("       先构建：cmd /c \"tools\\proxy\\build_proxy_full.bat\"")
        return 3

    gamedir = Path(args.gamedir) if args.gamedir else find_game_dir()
    if not gamedir or not gamedir.exists():
        print("[FAIL] 找不到游戏目录。用 --gamedir 指定，例如：")
        print(r'       --gamedir "D:\Game\weGameApps\英雄联盟\Game"')
        return 3

    dst = gamedir / TARGET_NAME
    src_hash = sha256(src)

    print(f"source : {src.resolve()}")
    print(f"        {src.stat().st_size} bytes  {src_hash[:16]}...")
    print(f"target : {dst}")
    print(f"系统 hid.dll: {SYSTEM_HID}  (绝不会被覆盖)")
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
        print(f"[{label}] {why}")
        if code == 1:
            print()
            print("放回方法：")
            print(f'  python {Path(__file__).name} --once')
        return code

    if args.once:
        wrote = try_restore(dst, src, src_hash, args.quiet)
        return 0 if (wrote or status(dst, src_hash)[0] == 0) else 1

    # --watch
    print(f"守护中，每 {args.interval:g}s 检查一次。Ctrl+C 退出。")
    print("提示：不要在 WeGame 里点「修复 / 验证游戏完整性」，那是触发删除的动作。")
    print()
    last = None
    try:
        while True:
            code, why = status(dst, src_hash)
            if code != last:
                ts = time.strftime("%H:%M:%S")
                print(f"  {ts}  state={why}")
                last = code
            if code in (1,):
                try_restore(dst, src, src_hash, args.quiet)
            time.sleep(max(1.0, args.interval))
    except KeyboardInterrupt:
        print("\n已停止。")
        return 0


if __name__ == "__main__":
    sys.exit(main())
