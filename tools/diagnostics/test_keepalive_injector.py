# -*- coding: utf-8 -*-
"""Focused checks for the R3nzSkin 注入程序 GUI/CLI changes.

Covers the behaviors added on top of the watchdog core:
  1. -Status / GUI self-test show the hid.dll version (1.3.5.0)
  2. GUI self-test reports a valid window/client size at the active DPI
  3. -Uninstall (without -GameDir) finds the game folder from watch.json and
     deletes the hid.dll this program deployed there
  4. -Uninstall never deletes a foreign hid.dll
  5. The executable carries the embedded application icon (resource 101)
"""
import ctypes
import ctypes.wintypes as wt
import json
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRCDIR = ROOT / "artifacts" / "proxy"
EXE_SRC = ROOT / "artifacts" / "keepalive" / "keepalive.exe"
results = []


def record(name, good, detail=""):
    results.append((name, good, detail))
    print("  %s %s%s" % ("OK  " if good else "FAIL", name, (" -- " + detail) if detail else ""))


def run_exe(args, timeout=120):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=timeout)


def main():
    src_dll = SRCDIR / "hid.dll"
    if not src_dll.exists() or not EXE_SRC.exists():
        print("missing build artifacts -- build keepalive + hid.dll first")
        return 1

    work = Path(tempfile.mkdtemp(prefix="injector_ui_"))
    try:
        dist = work / "dist"
        dist.mkdir()
        shutil.copy2(EXE_SRC, dist / "R3nzSkinInjector.exe")
        shutil.copy2(src_dll, dist / "hid.dll")
        exe = dist / "R3nzSkinInjector.exe"

        print("[1] install + status version")
        game = work / "Game"
        game.mkdir()
        (game / "League of Legends.exe").write_bytes(b"MZ")
        target = work / "R3nzSkin"
        startup = work / "Startup"
        startup.mkdir()
        r = run_exe([exe, "-Install", "-GameDir", game, "-TargetRoot", target,
                     "-StartupDir", startup, "-NoLaunch"])
        record("install exit 0", r.returncode == 0, "rc=%s" % r.returncode)
        record("hid.dll deployed", (game / "hid.dll").exists())
        r = run_exe([exe, "-Status", "-GameDir", game, "-TargetRoot", target, "-StartupDir", startup])
        record("status shows hid.dll version (trimmed 1.3.5)",
               "版本 1.3.5" in r.stdout and "1.3.5.0" not in r.stdout,
               r.stdout.strip().splitlines()[-1] if r.stdout else "")
        record("status marks our build", "我们的构建" in r.stdout)

        print("[2] GUI self-test (version + layout)")
        r = run_exe([exe, "-Gui", "-GuiSelfTest", "-GameDir", game, "-TargetRoot", target,
                     "-StartupDir", startup])
        ok = (r.returncode == 0 and "GUI_SELFTEST OK" in r.stdout
              and str(game).lower() in r.stdout.lower() and "版本 1.3.5" in r.stdout
              and "1.3.5.0" not in r.stdout)
        record("GUI self-test reports dir + version", ok, r.stdout.strip()[-120:])
        client_ok = False
        dpi = 0
        for tok in r.stdout.split():
            if tok.startswith("client=") and "x" in tok:
                w, h = tok[7:].split("x", 1)
                client_ok = int(w) >= 640 and int(h) >= 550
            if tok.startswith("dpi="):
                dpi = int(tok[4:])
        record("GUI client area meets minimum size", client_ok, "dpi=%d" % dpi)

        print("[3] -Uninstall auto-detects game folder and removes our hid.dll")
        r = run_exe([exe, "-Uninstall", "-TargetRoot", target, "-StartupDir", startup])
        record("uninstall exit 0", r.returncode == 0, "rc=%s" % r.returncode)
        record("game dir hid.dll removed", not (game / "hid.dll").exists())
        record("install dir removed", not target.exists())
        record("uninstall output mentions game hid.dll", "已删除游戏目录 hid.dll" in r.stdout)

        print("[4] -Uninstall preserves a foreign hid.dll")
        game2 = work / "Game2"
        game2.mkdir()
        foreign = b"NOT-OUR-DLL" * 400
        (game2 / "hid.dll").write_bytes(foreign)
        target2 = work / "R3nzSkin2"
        startup2 = work / "Startup2"
        startup2.mkdir()
        r = run_exe([exe, "-Install", "-GameDir", game2, "-TargetRoot", target2,
                     "-StartupDir", startup2, "-NoLaunch"])
        record("install with foreign dll exit 0", r.returncode == 0, "rc=%s" % r.returncode)
        record("foreign dll not overwritten by install", (game2 / "hid.dll").read_bytes() == foreign)
        r = run_exe([exe, "-Uninstall", "-TargetRoot", target2, "-StartupDir", startup2])
        record("uninstall with foreign dll exit 0", r.returncode == 0, "rc=%s" % r.returncode)
        record("foreign dll preserved by uninstall", (game2 / "hid.dll").read_bytes() == foreign)
        record("uninstall output says foreign dll kept", "不是本程序的版本，未删除" in r.stdout)

        print("[5] embedded icon resource")
        k32 = ctypes.windll.kernel32
        k32.LoadLibraryExW.restype = wt.HMODULE
        k32.LoadLibraryExW.argtypes = [wt.LPCWSTR, wt.HANDLE, wt.DWORD]
        k32.FreeLibrary.argtypes = [wt.HMODULE]
        h = k32.LoadLibraryExW(str(exe), None, 0x00000002)  # LOAD_LIBRARY_AS_DATAFILE
        has_icon = False
        if h:
            k32.FindResourceW.restype = wt.HRSRC
            k32.FindResourceW.argtypes = [wt.HMODULE, ctypes.c_void_p, ctypes.c_void_p]
            res = k32.FindResourceW(h, ctypes.c_void_p(101), ctypes.c_void_p(14))  # RT_GROUP_ICON
            has_icon = bool(res)
            k32.FreeLibrary(h)
        record("exe embeds app icon (resource 101)", has_icon)

        print("[6] newer hid.dll in game folder: old injector keeps it as the backup source")
        game3 = work / "Game3"
        game3.mkdir()
        newer = src_dll.read_bytes() + b"\x00"   # same version resource, different build
        (game3 / "hid.dll").write_bytes(newer)
        target3 = work / "R3nzSkin3"
        startup3 = work / "Startup3"
        startup3.mkdir()
        r = run_exe([exe, "-Install", "-GameDir", game3, "-TargetRoot", target3,
                     "-StartupDir", startup3, "-NoLaunch"])
        record("install with game-side hid.dll exits 0", r.returncode == 0, "rc=%s" % r.returncode)
        record("game-side hid.dll untouched", (game3 / "hid.dll").read_bytes() == newer)
        bak3 = target3 / "hid.dll"
        record("backup taken from game-side hid.dll, not bundled older copy",
               bak3.exists() and bak3.read_bytes() == newer,
               r.stdout.strip().splitlines()[2] if len(r.stdout.strip().splitlines()) > 2 else "")
        r = run_exe([exe, "-Uninstall", "-TargetRoot", target3, "-StartupDir", startup3])
        record("uninstall after version-agnostic install exits 0", r.returncode == 0, "rc=%s" % r.returncode)
        record("game-side hid.dll removed by uninstall", not (game3 / "hid.dll").exists())

        print("[7] uninstall kills a leftover watcher without watcher.pid")
        game4 = work / "Game4"
        game4.mkdir()
        target4 = work / "R3nzSkin4"
        startup4 = work / "Startup4"
        startup4.mkdir()
        r = run_exe([exe, "-Install", "-GameDir", game4, "-TargetRoot", target4,
                     "-StartupDir", startup4, "-NoLaunch"])
        record("install for leftover-watcher test", r.returncode == 0, "rc=%s" % r.returncode)
        log4 = target4 / "keepalive.log"
        pw = subprocess.Popen(
            [str(target4 / "keepalive.exe"), "-Watch", "-GameDir", str(game4),
             "-Backup", str(target4 / "hid.dll"), "-Log", str(log4)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        t0 = time.time()
        while time.time() - t0 < 8 and not (log4.exists() and "START " in log4.read_text(encoding="utf-8", errors="replace")):
            time.sleep(0.05)
        record("watcher started for leftover test", pw.poll() is None)
        pidfile = target4 / "watcher.pid"
        record("watcher.pid exists before delete", pidfile.exists())
        try:
            pidfile.unlink()
        except OSError:
            pass
        # Simulate an old persistent watcher whose pid file is gone; uninstall
        # must still stop it, otherwise it restores hid.dll right after delete.
        r = run_exe([exe, "-Uninstall", "-TargetRoot", target4, "-GameDir", game4,
                     "-StartupDir", startup4])
        record("uninstall with orphan watcher exits 0", r.returncode == 0, "rc=%s" % r.returncode)
        record("orphan watcher terminated by uninstall", pw.poll() is not None)
        record("game hid.dll removed with orphan watcher", not (game4 / "hid.dll").exists())
        if pw.poll() is None:
            pw.terminate()
    finally:
        shutil.rmtree(work, ignore_errors=True)

    ok = sum(1 for _, g, _ in results if g)
    print()
    print("pass=%d fail=%d" % (ok, len(results) - ok))
    if ok == len(results):
        print("VERDICT: PASS - injector UI / uninstall checks passed.")
        return 0
    print("VERDICT: FAIL")
    for n, g, d in results:
        if not g:
            print("  - %s (%s)" % (n, d))
    return 1


if __name__ == "__main__":
    sys.exit(main())
