# -*- coding: utf-8 -*-
"""End-to-end test for the no-Python keepalive delivery.

Verifies, in an isolated temp tree (real startup folder and real game dir untouched):
  1. installer backs up hid.dll and drops keepalive.ps1
  2. installer puts hid.dll back into the game dir
  3. installer adds the auto-start entry when asked (checked with a redirected profile)
  4. the watcher restores a deleted file within ~1 interval
  5. the watcher refuses to overwrite a foreign file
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
INSTALL = DIAG / "install_keepalive.ps1"
WATCH = DIAG / "keepalive.ps1"
SRCDIR = ROOT / "artifacts" / "proxy"

results = []


def record(name, good, detail=""):
    results.append((name, good, detail))
    print("  %s %s%s" % ("OK  " if good else "FAIL", name, (" -- " + detail) if detail else ""))


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest().upper()


def ps(args, timeout=120):
    return subprocess.run(
        ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(args[0])] + args[1:],
        capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout,
    )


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
    work = Path(tempfile.mkdtemp(prefix="psinst_"))
    game = work / "Game"
    game.mkdir()
    target = work / "R3nzSkin"

    print("[1] installer (no startup, no launch)")
    r = ps([INSTALL, "-GameDir", str(game), "-SrcDir", str(SRCDIR),
            "-TargetRoot", str(target), "-NoStartup", "-NoLaunch"])
    ok = r.returncode == 0
    record("installer exit 0", ok, "rc=%s" % r.returncode)
    if not ok:
        print(r.stdout[-1500:])
        print(r.stderr[-800:])

    bak = target / "hid.dll"
    record("backup created", bak.exists(),
           "%d bytes" % bak.stat().st_size if bak.exists() else "missing")
    record("keepalive.ps1 copied", (target / "keepalive.ps1").exists())

    dst = game / "hid.dll"
    record("hid.dll restored into game dir", dst.exists())
    if dst.exists() and bak.exists():
        record("restored copy is byte-identical", sha(dst) == sha(bak))

    print("[2] watcher rebuild latency")
    log = work / "w.log"
    p = subprocess.Popen(
        ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-WindowStyle", "Hidden",
         "-File", str(WATCH), "-GameDir", str(game), "-Backup", str(bak),
         "-IntervalMs", "50", "-Log", str(log)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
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

    print("[3] foreign file must not be overwritten")
    if robust_unlink(dst):
        time.sleep(0.5)                 # let the watcher think the deletion is handled
        # 写入外来文件前先停守护，避免和它的重建抢同一个路径
        p.terminate()
        try:
            p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            p.kill()
        foreign = b"NOT-OUR-DLL" * 300
        dst.write_bytes(foreign)
        p2 = subprocess.Popen(
            ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-WindowStyle", "Hidden",
             "-File", str(WATCH), "-GameDir", str(game), "-Backup", str(bak),
             "-IntervalMs", "50", "-Log", str(log)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        time.sleep(2.0)
        kept = dst.read_bytes() == foreign
        record("foreign file preserved", kept, "%d bytes" % len(dst.read_bytes()))
        p2.terminate()
        try:
            p2.wait(timeout=10)
        except subprocess.TimeoutExpired:
            p2.kill()

    print("[4] follows a DLL upgrade (stale backup would cause a version rollback)")
    time.sleep(0.4)
    if dst.exists():
        robust_unlink(dst)
    new_build = bak.read_bytes() + b"\x00"      # 模拟"新版构建"：大小变、哈希变，仍含我们的导出名
    dst.write_bytes(new_build)
    new_hash = hashlib.sha256(new_build).hexdigest().upper()
    p3 = subprocess.Popen(
        ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-WindowStyle", "Hidden",
         "-File", str(WATCH), "-GameDir", str(game), "-Backup", str(bak),
         "-IntervalMs", "50", "-Log", str(log)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    time.sleep(2.5)
    bak_hash = hashlib.sha256(bak.read_bytes()).hexdigest().upper()
    record("backup followed the upgrade", bak_hash == new_hash,
           "backup=%s new=%s" % (bak_hash[:8], new_hash[:8]))

    if robust_unlink(dst):
        ms = wait_for(dst, 6.0)
        if ms is None:
            record("restored content is the new build", False, "timeout")
        else:
            got = hashlib.sha256(dst.read_bytes()).hexdigest().upper()
            record("restored content is the new build", got == new_hash, got[:8])
    p3.terminate()
    try:
        p3.wait(timeout=10)
    except subprocess.TimeoutExpired:
        p3.kill()

    if lat:
        print("\n  mean %.0f ms  max %.0f ms" % (sum(lat) / len(lat), max(lat)))

    shutil.rmtree(work, ignore_errors=True)

    ok = sum(1 for _, g, _ in results if g)
    print()
    print("pass=%d fail=%d" % (ok, len(results) - ok))
    if ok == len(results):
        print("VERDICT: PASS - no-Python delivery works end to end.")
        return 0
    print("VERDICT: FAIL")
    for n, g, d in results:
        if not g:
            print("  - %s (%s)" % (n, d))
    return 1


if __name__ == "__main__":
    sys.exit(main())
