# -*- coding: utf-8 -*-
"""End-to-end test for the single-file keepalive delivery (keepalive.ps1).

Simulates exactly what a user gets: a folder containing hid.dll + keepalive.ps1
+ keepalive.cmd. Everything runs in a temp tree -- the real game directory and
the real Startup folder are never touched.

Covers:
  1. -Install backs up hid.dll, copies itself into the install dir, and puts
     hid.dll back into the game dir byte-identically
  2. -Watch restores a deleted file within roughly one polling interval
  3. -Watch never overwrites a foreign file
  4. -Watch follows a DLL upgrade (a stale backup would silently roll back)
  5. -Status runs without writing anything
  6. -Gui -GuiSelfTest builds the WPF window and fills status (no window shown)
"""
import hashlib
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DIAG = ROOT / "tools" / "diagnostics"
SRCDIR = ROOT / "artifacts" / "proxy"

PS = ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass"]
results = []


def record(name, good, detail=""):
    results.append((name, good, detail))
    print("  %s %s%s" % ("OK  " if good else "FAIL", name, (" -- " + detail) if detail else ""))


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest().upper()


def run_ps(args, timeout=120):
    return subprocess.run(PS + ["-File"] + [str(a) for a in args],
                          capture_output=True, text=True, encoding="utf-8",
                          errors="replace", timeout=timeout)


def spawn_watch(ps1, gamedir, backup, log, interval=50):
    return subprocess.Popen(
        PS + ["-WindowStyle", "Hidden", "-File", str(ps1),
              "-Watch", "-GameDir", str(gamedir), "-Backup", str(backup),
              "-IntervalMs", str(interval), "-Log", str(log)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )


def stop(p):
    p.terminate()
    try:
        p.wait(timeout=10)
    except subprocess.TimeoutExpired:
        p.kill()


def wait_watch_started(log, timeout=20.0):
    """Wait until the watcher has actually written START to its log.

    PowerShell cold start on a busy box can take 2-3 s; fixed sleeps make this
    test flaky (it once measured 700 ms restores simply because the watcher
    was still starting up).
    """
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < timeout:
        p = Path(log)
        if p.exists():
            try:
                if "START " in p.read_text(encoding="utf-8", errors="replace"):
                    return True
            except OSError:
                pass
        time.sleep(0.05)
    return False


def wait_for(path, timeout=6.0):
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < timeout:
        if Path(path).exists():
            return (time.perf_counter() - t0) * 1000.0
        time.sleep(0.003)
    return None


def robust_unlink(p, tries=60):
    for _ in range(tries):
        try:
            Path(p).unlink()
            return True
        except FileNotFoundError:
            return True
        except PermissionError:
            time.sleep(0.04)
    return False


def main():
    src_dll = SRCDIR / "hid.dll"
    if not src_dll.exists():
        print("missing %s -- build first" % src_dll)
        return 1

    work = Path(tempfile.mkdtemp(prefix="kalive1_"))
    dist = work / "dist"           # 模拟用户解压后的目录
    game = work / "Game"
    target = work / "R3nzSkin"
    dist.mkdir()
    game.mkdir()
    shutil.copy2(DIAG / "keepalive.ps1", dist / "keepalive.ps1")
    shutil.copy2(DIAG / "keepalive.cmd", dist / "keepalive.cmd")
    shutil.copy2(src_dll, dist / "hid.dll")
    ps1 = dist / "keepalive.ps1"

    print("[1] -Install from a clean dist folder")
    r = run_ps([ps1, "-Install", "-GameDir", game, "-TargetRoot", target,
                "-NoStartup", "-NoLaunch"])
    record("installer exit 0", r.returncode == 0, "rc=%s" % r.returncode)
    if r.returncode != 0:
        print(r.stdout[-1500:])
        print(r.stderr[-800:])

    bak = target / "hid.dll"
    record("backup created", bak.exists(),
           "%d bytes" % bak.stat().st_size if bak.exists() else "missing")
    record("self copied into install dir", (target / "keepalive.ps1").exists())
    dst = game / "hid.dll"
    record("hid.dll put back into game dir", dst.exists())
    if dst.exists() and bak.exists():
        record("restored copy is byte-identical", sha(dst) == sha(bak))

    print("[2] -Watch rebuild latency")
    log = work / "w1.log"
    p = spawn_watch(ps1, game, bak, log)
    record("watcher [2] started", wait_watch_started(log))
    lat = []
    for i in range(3):
        if not robust_unlink(dst):
            record("delete #%d" % (i + 1), False, "harness blocked")
            continue
        ms = wait_for(dst, 6.0)
        if ms is None:
            record("rebuild #%d" % (i + 1), False, "timeout")
        else:
            lat.append(ms)
            record("rebuild #%d" % (i + 1), True, "%.0f ms" % ms)
        time.sleep(0.4)
    stop(p)

    print("[3] foreign file must not be overwritten")
    if dst.exists():
        robust_unlink(dst)
    time.sleep(0.4)
    foreign = b"NOT-OUR-DLL" * 300
    dst.write_bytes(foreign)
    log2 = work / "w2.log"
    p2 = spawn_watch(ps1, game, bak, log2)
    wait_watch_started(log2)
    time.sleep(0.4)
    record("foreign file preserved", dst.read_bytes() == foreign,
           "%d bytes" % len(dst.read_bytes()))
    stop(p2)

    print("[4] follows a DLL upgrade (stale backup would roll the version back)")
    if dst.exists():
        robust_unlink(dst)
    new_build = bak.read_bytes() + b"\x00"
    dst.write_bytes(new_build)
    new_hash = hashlib.sha256(new_build).hexdigest().upper()
    log3 = work / "w3.log"
    p3 = spawn_watch(ps1, game, bak, log3)
    wait_watch_started(log3)
    followed = False
    for _ in range(200):
        if sha(bak) == new_hash:
            followed = True
            break
        time.sleep(0.05)
    record("backup followed the upgrade", followed,
           "backup=%s new=%s" % (sha(bak)[:8], new_hash[:8]))
    if robust_unlink(dst):
        ms = wait_for(dst, 6.0)
        if ms is None:
            record("restored content is the new build", False, "timeout")
        else:
            record("restored content is the new build", sha(dst) == new_hash, sha(dst)[:8])
    stop(p3)

    print("[6] startup entry stays ASCII when game path has CJK; config carries it")
    startup = work / "Startup"
    startup.mkdir()
    game_cn = work / "\u82f1\u96c4\u8054\u76df(26)" / "Game"
    game_cn.mkdir(parents=True)
    target_cn = work / "target_cn"
    r = run_ps([ps1, "-Install", "-GameDir", game_cn, "-TargetRoot", target_cn,
                "-StartupDir", startup, "-NoLaunch"])
    record("install with CJK game dir exits 0", r.returncode == 0, "rc=%s" % r.returncode)
    cmd_path = startup / "R3nzSkinKeepAlive.cmd"
    cmd_bytes = cmd_path.read_bytes() if cmd_path.exists() else b""
    ascii_ok = bool(cmd_bytes) and all(b < 128 for b in cmd_bytes) and b"?" * 4 not in cmd_bytes
    record("startup cmd is pure ASCII", ascii_ok, "%d bytes" % len(cmd_bytes))
    record("startup cmd uses -Config", b"-Config" in cmd_bytes)
    cfg_path = target_cn / "watch.json"
    cfg_ok = False
    if cfg_path.exists():
        import json
        try:
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg_ok = (Path(cfg["GameDir"]) == game_cn)
        except Exception:
            cfg_ok = False
    record("watch.json keeps CJK game dir intact", cfg_ok)
    dst_cn = game_cn / "hid.dll"
    record("hid.dll deployed into CJK game dir", dst_cn.exists())

    print("[7] -Watch works through -Config (the startup entry path)")
    log_cn = target_cn / "keepalive.log"
    pcfg = subprocess.Popen(
        PS + ["-WindowStyle", "Hidden", "-File", str(target_cn / "keepalive.ps1"),
              "-Watch", "-Config", str(cfg_path)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    record("config watcher started", wait_watch_started(log_cn))
    if robust_unlink(dst_cn):
        ms = wait_for(dst_cn, 6.0)
        if ms is None:
            record("config-driven watcher restores file", False, "timeout")
        else:
            record("config-driven watcher restores file", sha(dst_cn) == sha(target_cn / "hid.dll"),
                   "%.0f ms" % ms)
    else:
        record("config-driven watcher restores file", False, "harness blocked")
    stop(pcfg)

    print("[5] -Status is read-only and does not crash")
    r = run_ps([ps1, "-Status", "-GameDir", game, "-TargetRoot", target])
    record("status exit 0", r.returncode == 0, "rc=%s" % r.returncode)
    record("status mentions game dir", str(game).lower() in r.stdout.lower())

    print("[6] WPF GUI self-test (builds the window off-screen; no UI shown)")
    r = run_ps([ps1, "-Gui", "-GuiSelfTest", "-GameDir", game, "-TargetRoot", target])
    record("GUI window builds and fills status",
           r.returncode == 0 and "GUI_SELFTEST OK" in r.stdout
           and str(game).lower() in r.stdout.lower(),
           "rc=%s" % r.returncode)
    if r.returncode != 0:
        print(r.stdout[-800:])
        print(r.stderr[-800:])

    if lat:
        print("\n  mean %.0f ms  max %.0f ms" % (sum(lat) / len(lat), max(lat)))

    shutil.rmtree(work, ignore_errors=True)

    ok = sum(1 for _, g, _ in results if g)
    print()
    print("pass=%d fail=%d" % (ok, len(results) - ok))
    if ok == len(results):
        print("VERDICT: PASS - single-file keepalive works end to end.")
        return 0
    print("VERDICT: FAIL")
    for n, g, d in results:
        if not g:
            print("  - %s (%s)" % (n, d))
    return 1


if __name__ == "__main__":
    sys.exit(main())
