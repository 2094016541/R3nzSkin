#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""test_proxy_pin.py -- 回归：宿主 FreeLibrary 后代理 DLL 必须保持可用。

根因（docs/44）：宿主 LoadLibrary("hid.dll") 后约 0.35s 就调用 FreeLibrary，
但代理里还有 payload_thread / DllAttach 线程在跑。未 PIN 时模块被解除映射，
线程醒来返回到已释放代码页 -> 进程崩溃（现场常表现为崩在复用了该地址的
ace-trace.dll）。

旧版（未 PIN）在本测试下：子进程在 FreeLibrary 后 6 秒内崩溃退出；
新版（PIN）：LoadLibrary -> FreeLibrary -> 再次 LoadLibrary -> 等 5 秒 ->
调用导出 HidD_GetHidGuid 仍正常，且日志含 "pinned OK"、只有一次 ATTACH、
没有 PROCESS_DETACH (FreeLibrary)。

用法：
  python tools/diagnostics/test_proxy_pin.py                  # 测当前构建
  python tools/diagnostics/test_proxy_pin.py path\\to\\old.dll # 反向验证（应崩溃）

R1 说明：心跳日志默认静默（仅 R3NZSKIN_DIAG_LOG=1 时写）。本测试需要读
%TEMP%\\r3nz_proxy_attach_<pid>.log 来断言 pinned OK / 单次 ATTACH，
所以只给子进程注入 R3NZSKIN_DIAG_LOG=1，不改变被测 DLL 的默认值。
"""
import ctypes
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROXY = ROOT / "artifacts" / "proxy" / "hid.dll"
EXPECT_GUID = "b2551e4d6ff1cf1188cb001111000030"


def child(path):
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.LoadLibraryW.argtypes = [ctypes.c_wchar_p]; k.LoadLibraryW.restype = ctypes.c_void_p
    k.FreeLibrary.argtypes = [ctypes.c_void_p]; k.FreeLibrary.restype = ctypes.c_int
    k.GetProcAddress.argtypes = [ctypes.c_void_p, ctypes.c_char_p]; k.GetProcAddress.restype = ctypes.c_void_p

    pid = os.getpid()
    # 同一 pid 的历史日志是追加写的（PID 会复用）；本次测试前先删掉同名旧日志，
    # 否则 attach_count 会把上一次运行的 "PROCESS_ATTACH" 也算进去。
    logp = Path(os.environ.get("TEMP", r"C:\Windows\Temp")) / ("r3nz_proxy_attach_%d.log" % pid)
    try:
        logp.unlink()
    except OSError:
        pass
    print("pid=%d" % pid, flush=True)
    h1 = k.LoadLibraryW(path)
    print("loaded1=%s" % hex(h1 or 0), flush=True)
    if not h1:
        return 2
    time.sleep(0.4)                 # 宿主在 ~346ms 后 FreeLibrary（现场数据）
    r = k.FreeLibrary(h1)
    print("freed=%d" % r, flush=True)
    # 不要立刻重新加载：旧版未 PIN 时 DllAttach 会在 3s 醒来并踩到已解除映射的
    # 代码页 -> 崩溃（现场正是这个时序）。PIN 后模块仍在，线程继续运行。
    time.sleep(4.5)
    h2 = k.LoadLibraryW(path)       # 宿主之后会再次加载同一路径
    print("loaded2=%s" % hex(h2 or 0), flush=True)
    if not h2:
        return 3
    time.sleep(1.0)
    proc = k.GetProcAddress(h2, b"HidD_GetHidGuid")
    if not proc:
        print("getproc=fail", flush=True)
        return 4
    fn = ctypes.CFUNCTYPE(ctypes.c_ubyte, ctypes.c_void_p)(proc)
    buf = ctypes.create_string_buffer(16)
    fn(ctypes.cast(buf, ctypes.c_void_p))
    print("guid=%s h1_eq_h2=%s" % (bytes(buf).hex(), h1 == h2), flush=True)
    print("SURVIVED", flush=True)
    return 0


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--child":
        return child(sys.argv[2])
    dll = Path(sys.argv[1]) if len(sys.argv) > 1 else PROXY
    if not dll.exists():
        print("missing %s -- build first" % dll)
        return 2
    # R1：心跳默认静默，本回归需要心跳日志 → 仅对子进程显式 opt-in。
    env = dict(os.environ)
    env["R3NZSKIN_DIAG_LOG"] = "1"
    r = subprocess.run([sys.executable, str(Path(__file__)), "--child", str(dll)],
                       capture_output=True, text=True, timeout=60, env=env)
    out = r.stdout or ""
    print(out.strip())
    if r.returncode != 0:
        print("FAIL: child crashed/exited rc=%s (unpinned build? expected for old DLL)" % r.returncode)
        return 1
    lines = dict(l.split("=", 1) for l in out.strip().splitlines() if "=" in l)
    pid = lines.get("pid", "")
    guid_val = (lines.get("guid", "").split(" ")[0])
    ok = (guid_val == EXPECT_GUID) and ("SURVIVED" in out)
    logp = Path(os.environ.get("TEMP", r"C:\Windows\Temp")) / ("r3nz_proxy_attach_%s.log" % pid)
    logtxt = logp.read_text(encoding="utf-8", errors="replace") if logp.exists() else ""
    has_pin = "pinned OK" in logtxt
    attach_n = logtxt.count("DllMain PROCESS_ATTACH  hid.dll proxy reached")
    no_free_detach = "DllMain PROCESS_DETACH (FreeLibrary)" not in logtxt
    print("log: %s  pinned_ok=%s attach_count=%d no_free_detach=%s" % (logp.name, has_pin, attach_n, no_free_detach))
    if not (ok and has_pin and attach_n == 1 and no_free_detach):
        print("FAIL: pin/regression check (ok=%s has_pin=%s attach=%d no_free_detach=%s)" % (ok, has_pin, attach_n, no_free_detach))
        return 1
    print("OK: survives host FreeLibrary + reload; module pinned; single attach; no FreeLibrary detach")
    return 0


if __name__ == "__main__":
    sys.exit(main())
