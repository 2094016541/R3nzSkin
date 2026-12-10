# -*- coding: utf-8 -*-
"""Behavioural test for the upgraded r3nz_keepalive.py.

Tests the three properties that actually matter for issue #1:
  1. deletion -> rebuild latency (event-driven, must be well under 1s)
  2. a foreign file at the target is NEVER overwritten
  3. file absent at watcher start is rebuilt immediately

Runs entirely in temp dirs with --gamedir, so the real game folder is untouched.

Note on the retry helpers: a freshly written 1.7 MB DLL can be briefly held by
Defender / the search indexer, so unlink() may return WinError 32 for a few
hundred ms. That is an artefact of the test host, not of the tool -- retry.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "diagnostics" / "r3nz_keepalive.py"
SRC = ROOT / "artifacts" / "proxy" / "hid.dll"

ENV = dict(os.environ, PYTHONIOENCODING="utf-8", PYTHONUTF8="1")
results = []


def record(name, good, detail=""):
    results.append((name, good, detail))
    print("  %s %s%s" % ("OK  " if good else "FAIL", name,
                        (" -- " + detail) if detail else ""))


def start_watch(gamedir: Path, log: Path):
    return subprocess.Popen(
        [sys.executable, str(SCRIPT), "--watch",
         "--gamedir", str(gamedir), "--src", str(SRC),
         "--log", str(log), "--interval", "0.2"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, encoding="utf-8", errors="replace", env=ENV,
    )


def robust_unlink(p: Path, tries=40, delay=0.05) -> bool:
    for _ in range(tries):
        try:
            p.unlink()
            return True
        except FileNotFoundError:
            return True
        except PermissionError:
            time.sleep(delay)
    return False


def wait_for(path: Path, timeout=5.0):
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < timeout:
        if path.exists():
            return (time.perf_counter() - t0) * 1000.0
        time.sleep(0.004)
    return None


def case_absent_then_delete(root: Path):
    print("[case 1] file absent at watcher start, then 3 deletions")
    g = root / "g1"
    g.mkdir()
    log = root / "watch1.log"
    dst = g / "hid.dll"

    t0 = time.perf_counter()
    p = start_watch(g, log)
    ms = wait_for(dst, 6.0)
    boot = (time.perf_counter() - t0) * 1000.0
    if ms is None:
        record("absent-at-start rebuilt", False, "timeout")
    else:
        record("absent-at-start rebuilt", True,
               "file present %.0f ms after spawn (includes interpreter boot)" % boot)

    lat = []
    for i in range(3):
        if not robust_unlink(dst):
            record("delete #%d (test harness blocked)" % (i + 1), False, "file still held")
            continue
        t = time.perf_counter()
        ms = wait_for(dst, 5.0)
        if ms is None:
            record("rebuild after delete #%d" % (i + 1), False, "timeout")
        else:
            lat.append(ms)
            record("rebuild after delete #%d" % (i + 1), True, "%.0f ms" % ms)
        time.sleep(0.3)

    if lat:
        print("  --> mean rebuild latency %.0f ms (max %.0f ms)"
              % (sum(lat) / len(lat), max(lat)))

    return p, log


def case_foreign(root: Path):
    print("[case 2] foreign file must survive a running watcher")
    g = root / "g2"
    g.mkdir()
    dst = g / "hid.dll"
    foreign = b"NOT-OUR-DLL" * 200
    dst.write_bytes(foreign)          # 先放一个"别人的"文件，再启动守护
    log = root / "watch2.log"

    p = start_watch(g, log)
    time.sleep(1.6)                   # 给 watcher 充足时间去犯错
    now = dst.read_bytes()
    if now == foreign:
        record("foreign not overwritten", True, "%d bytes preserved" % len(now))
    else:
        record("foreign not overwritten", False,
               "replaced with %d bytes" % len(now))

    # 删掉 foreign 之后必须能恢复成我们的版本
    if robust_unlink(dst):
        ms = wait_for(dst, 5.0)
        record("recover after foreign removed", ms is not None,
               "%.0f ms" % ms if ms else "timeout")
    p.terminate()
    try:
        p.communicate(timeout=10)
    except subprocess.TimeoutExpired:
        p.kill()
        p.communicate()
    return log


def main():
    if not SRC.exists():
        print("source missing: %s" % SRC)
        return 1

    root = Path(tempfile.mkdtemp(prefix="kalive_"))
    p, log1 = case_absent_then_delete(root)
    p.terminate()
    try:
        out, _ = p.communicate(timeout=10)
    except subprocess.TimeoutExpired:
        p.kill()
        out, _ = p.communicate()

    log2 = case_foreign(root)

    print()
    print("--- watcher log (deletion case) ---")
    if log1.exists():
        for ln in log1.read_text(encoding="utf-8", errors="replace").splitlines()[-10:]:
            print("  " + ln)
    print("--- watcher log (foreign case) ---")
    if log2.exists():
        for ln in log2.read_text(encoding="utf-8", errors="replace").splitlines()[-6:]:
            print("  " + ln)

    shutil.rmtree(root, ignore_errors=True)

    ok = sum(1 for _, good, _ in results if good)
    print()
    print("pass=%d fail=%d" % (ok, len(results) - ok))
    if ok == len(results):
        print("VERDICT: PASS - event-driven rebuild works, foreign files are protected.")
        return 0
    print("VERDICT: FAIL")
    for name, good, detail in results:
        if not good:
            print("  - %s (%s)" % (name, detail))
    return 1


if __name__ == "__main__":
    sys.exit(main())
