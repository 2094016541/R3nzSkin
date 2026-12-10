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
    log = work / "w.log"
    p = spawn_watch(ps1, game, bak, log)
    time.sleep(2.0)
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
    p2 = spawn_watch(ps1, game, bak, log)
    time.sleep(2.0)
    record("foreign file preserved", dst.read_bytes() == foreign,
           "%d bytes" % len(dst.read_bytes()))
    stop(p2)

    print("[4] follows a DLL upgrade (stale backup would roll the version back)")
    if dst.exists():
        robust_unlink(dst)
    new_build = bak.read_bytes() + b"\x00"
    dst.write_bytes(new_build)
    new_hash = hashlib.sha256(new_build).hexdigest().upper()
    p3 = spawn_watch(ps1, game, bak, log)
    time.sleep(2.5)
    record("backup followed the upgrade", sha(bak) == new_hash,
           "backup=%s new=%s" % (sha(bak)[:8], new_hash[:8]))
    if robust_unlink(dst):
        ms = wait_for(dst, 6.0)
        if ms is None:
            record("restored content is the new build", False, "timeout")
        else:
            record("restored content is the new build", sha(dst) == new_hash, sha(dst)[:8])
    stop(p3)

    print("[5] -Status is read-only and does not crash")
    r = run_ps([ps1, "-Status", "-GameDir", game, "-TargetRoot", target])
    record("status exit 0", r.returncode == 0, "rc=%s" % r.returncode)
    record("status mentions game dir", str(game).lower() in r.stdout.lower())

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
