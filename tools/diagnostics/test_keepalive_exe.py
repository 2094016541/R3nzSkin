# -*- coding: utf-8 -*-
"""End-to-end test for the single-file keepalive EXE (keepalive.exe).

Simulates what a user gets: a folder containing hid.dll + keepalive.exe.
Everything runs in a temp tree -- the real game directory and the real
Startup folder are never touched.

Covers:
  1. -Install backs up hid.dll, copies itself into the install dir, and puts
     hid.dll back into the game dir byte-identically (R2: no autostart by default)
  2. -Watch restores a deleted file within roughly one polling interval
  3. -Watch never overwrites a foreign file
  4. -Watch follows a DLL upgrade (a stale backup would silently roll back)
  5. -Status runs without writing anything
  6. -Gui -GuiSelfTest builds the GUI window data (no window shown)
  7. R2: only explicit -InstallStartup writes a startup entry, with the neutral
     name HidKeepAlive.cmd and pure ASCII content; watch.json carries the path
  8. -Watch works through -Config (the startup entry path)
  9. -Uninstall stops watcher and removes startup entries (neutral + legacy)
 10. R2 defaults: -Install writes no autostart; the launched watcher exits when
     no game process appears within -GameWaitMs; Run/RunOnce keys untouched
 11. R2 on-demand: watcher follows the watched process -- restores while it is
     alive, exits by itself when it exits, stops restoring afterwards
 12. R2 startup race: game already running + file deleted before the watcher
     starts -> the watcher restores at startup, then follows the process
 13. R2: watcher started before the game waits for it, follows it, exits
 14. R2 delete-replay latency with the watched process alive (8 samples)
 15. R2 -Persistent (used only by the explicit autostart entry) keeps waiting
     beyond -GameWaitMs

Process watch uses -ProcName <name> with a harmless loopback sleeper copied to
a unique image name; the real game is never started and ACE is never touched.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

try:
    import winreg
except ImportError:  # pragma: no cover - non-Windows
    winreg = None

ROOT = Path(__file__).resolve().parents[2]
DIAG = ROOT / "tools" / "diagnostics"
SRCDIR = ROOT / "artifacts" / "proxy"
EXE_SRC = ROOT / "artifacts" / "keepalive" / "keepalive.exe"
results = []
procs = []

NEUTRAL = "HidKeepAlive.cmd"
LEGACY = "R3nzSkinKeepAlive.cmd"
DEFAULT_PROC = "League of Legends.exe"


def record(name, good, detail=""):
    results.append((name, good, detail))
    print("  %s %s%s" % ("OK  " if good else "FAIL", name, (" -- " + detail) if detail else ""))


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest().upper()


def run_exe(args, timeout=120):
    # args[0] is the exe to run (a temp copy: the workspace copy is blocked
    # from being spawned by some endpoint policies).
    return subprocess.run([str(a) for a in args],
                          capture_output=True, text=True, encoding="utf-8",
                          errors="replace", timeout=timeout)


def make_work():
    """Create a private work dir with plain mkdir (some sandboxes deny mkdtemp children)."""
    bases = []
    if os.environ.get("KALIVE_TEST_TMP"):
        bases.append(Path(os.environ["KALIVE_TEST_TMP"]))
    bases.append(Path(tempfile.gettempdir()))
    bases.append(ROOT / "artifacts" / "_r2" / "tmp")
    last = None
    for base in bases:
        try:
            base.mkdir(parents=True, exist_ok=True)
            for i in range(50):
                d = base / ("kalive_exe_%d_%d_%d" % (os.getpid(), int(time.time() * 1000) % 1000000, i))
                try:
                    d.mkdir()
                    return d
                except FileExistsError:
                    continue
        except OSError as e:
            last = e
            continue
    raise RuntimeError("cannot create work dir: %s" % last)


def read_log(log):
    try:
        return Path(log).read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ""


def spawn_watch(exe, gamedir, backup, log, interval=50, extra=()):
    cmd = [str(exe), "-Watch", "-GameDir", str(gamedir), "-Backup", str(backup),
           "-IntervalMs", str(interval), "-Log", str(log)]
    cmd += [str(x) for x in extra]
    p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    procs.append(p)
    return p


def spawn_dummy(work, name, seconds=60):
    """Harmless loopback sleeper under a unique image name (never a game process)."""
    dst = work / name
    if not dst.exists():
        src = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "ping.exe"
        shutil.copy2(src, dst)
    p = subprocess.Popen([str(dst), "-n", str(int(seconds)), "127.0.0.1"],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    procs.append(p)
    return p


def stop(p):
    if p is None:
        return
    if p.poll() is None:
        p.terminate()
        try:
            p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            p.kill()
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass


def wait_proc(p, timeout=6.0):
    try:
        return p.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        return None


def wait_watch_started(log, timeout=10.0):
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < timeout:
        if "START " in read_log(log):
            return True
        time.sleep(0.03)
    return False


def wait_log_contains(log, needle, timeout=10.0, proc=None):
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < timeout:
        if needle in read_log(log):
            return (time.perf_counter() - t0) * 1000.0
        if proc is not None and proc.poll() is not None:
            time.sleep(0.05)
            if needle in read_log(log):
                return (time.perf_counter() - t0) * 1000.0
            return None
        time.sleep(0.01)
    return None


def wait_for(path, timeout=5.0):
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < timeout:
        if Path(path).exists():
            return (time.perf_counter() - t0) * 1000.0
        time.sleep(0.003)
    return None


def robust_unlink(p, tries=80):
    for _ in range(tries):
        try:
            Path(p).unlink()
            return True
        except FileNotFoundError:
            return True
        except PermissionError:
            time.sleep(0.03)
    return False


def reg_run_snapshot():
    """Read-only snapshot of the Run/RunOnce keys (install must never write them)."""
    if winreg is None:
        return None
    out = {}
    for hive, sub in ((winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\Run"),
                      (winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\RunOnce"),
                      (winreg.HKEY_LOCAL_MACHINE, r"Software\Microsoft\Windows\CurrentVersion\Run"),
                      (winreg.HKEY_LOCAL_MACHINE, r"Software\Microsoft\Windows\CurrentVersion\RunOnce")):
        try:
            with winreg.OpenKey(hive, sub, 0, winreg.KEY_READ) as k:
                vals = []
                i = 0
                while True:
                    try:
                        n, v, _t = winreg.EnumValue(k, i)
                    except OSError:
                        break
                    vals.append((n, str(v)))
                    i += 1
                out[sub] = sorted(vals)
        except OSError as e:
            out[sub] = "ERR:%s" % e
    return out


def replay_latency(dst, count, gap=0.05):
    lat = []
    for i in range(count):
        if not robust_unlink(dst):
            record("delete #%d" % (i + 1), False, "harness blocked")
            continue
        ms = wait_for(dst, 5.0)
        if ms is None:
            record("rebuild #%d" % (i + 1), False, "timeout")
        else:
            lat.append(ms)
            record("rebuild #%d" % (i + 1), True, "%.1f ms" % ms)
        time.sleep(gap)
    return lat


def main():
    src_dll = SRCDIR / "hid.dll"
    if not src_dll.exists():
        print("missing %s -- build first" % src_dll)
        return 1
    if not EXE_SRC.exists():
        print("missing %s -- run tools/keepalive/build_keepalive.bat first" % EXE_SRC)
        return 1

    work = make_work()
    dist = work / "dist"           # simulates the folder the user unpacks
    game = work / "Game"
    target = work / "R3nzSkin"
    startup = work / "Startup"
    dist.mkdir()
    game.mkdir()
    startup.mkdir()
    shutil.copy2(EXE_SRC, dist / "keepalive.exe")
    shutil.copy2(src_dll, dist / "hid.dll")
    exe = dist / "keepalive.exe"
    print("work dir: %s" % work)

    try:
        print("[1] -Install from a clean dist folder (R2 default: no autostart)")
        reg0 = reg_run_snapshot()
        r = run_exe([exe, "-Install", "-GameDir", game, "-TargetRoot", target,
                     "-StartupDir", startup, "-NoLaunch"])
        record("installer exit 0", r.returncode == 0, "rc=%s" % r.returncode)
        if r.returncode != 0:
            print(r.stdout[-1500:])
            print(r.stderr[-800:])

        bak = target / "hid.dll"
        record("backup created", bak.exists(),
               "%d bytes" % bak.stat().st_size if bak.exists() else "missing")
        record("self copied into install dir", (target / "keepalive.exe").exists())
        dst = game / "hid.dll"
        record("hid.dll put back into game dir", dst.exists())
        if dst.exists() and bak.exists():
            record("restored copy is byte-identical", sha(dst) == sha(bak))
        record("default install writes no startup entry (dir empty)",
               not any(startup.iterdir()), "entries=%s" % [p.name for p in startup.iterdir()])
        record("default install touches no Run/RunOnce key", reg_run_snapshot() == reg0)
        cfg = json.loads((target / "watch.json").read_text(encoding="utf-8"))
        record("watch.json carries ProcName default", cfg.get("ProcName") == DEFAULT_PROC,
               "ProcName=%r" % cfg.get("ProcName"))

        print("[2] -Watch rebuild latency")
        log = work / "w1.log"
        p = spawn_watch(exe, game, bak, log)
        record("watcher [2] started", wait_watch_started(log))
        lat = replay_latency(dst, 3, gap=0.2)
        stop(p)

        print("[3] foreign file must not be overwritten")
        if dst.exists():
            robust_unlink(dst)
        time.sleep(0.2)
        foreign = b"NOT-OUR-DLL" * 300
        dst.write_bytes(foreign)
        log2 = work / "w2.log"
        p2 = spawn_watch(exe, game, bak, log2)
        wait_watch_started(log2)
        time.sleep(0.3)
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
        p3 = spawn_watch(exe, game, bak, log3)
        wait_watch_started(log3)
        followed = False
        for _ in range(200):
            if sha(bak) == new_hash:
                followed = True
                break
            time.sleep(0.03)
        record("backup followed the upgrade", followed,
               "backup=%s new=%s" % (sha(bak)[:8], new_hash[:8]))
        if robust_unlink(dst):
            ms = wait_for(dst, 5.0)
            if ms is None:
                record("restored content is the new build", False, "timeout")
            else:
                record("restored content is the new build", sha(dst) == new_hash, sha(dst)[:8])
        stop(p3)

        print("[7] R2: only explicit -InstallStartup writes neutral HidKeepAlive.cmd (pure ASCII)")
        game_cn = work / "\u82f1\u96c4\u8054\u76df(26)" / "Game"
        game_cn.mkdir(parents=True)
        target_cn = work / "target_cn"
        r = run_exe([exe, "-Install", "-InstallStartup", "-GameDir", game_cn, "-TargetRoot", target_cn,
                     "-StartupDir", startup, "-NoLaunch"])
        record("install -InstallStartup with CJK game dir exits 0", r.returncode == 0, "rc=%s" % r.returncode)
        cmd_path = startup / NEUTRAL
        cmd_bytes = cmd_path.read_bytes() if cmd_path.exists() else b""
        ascii_ok = bool(cmd_bytes) and all(b < 128 for b in cmd_bytes) and b"?" * 4 not in cmd_bytes
        record("neutral startup cmd %s written and pure ASCII" % NEUTRAL, ascii_ok,
               "%d bytes" % len(cmd_bytes))
        head = cmd_bytes.lower().split(b"start", 1)[0]
        record("neutral startup cmd header carries no brand string",
               bool(head) and b"r3nzskin" not in head and b"hidkeepalive" in head)
        record("neutral startup cmd launches -Watch -Config ... -Persistent",
               b"-Watch" in cmd_bytes and b"-Config" in cmd_bytes and b"-Persistent" in cmd_bytes)
        record("legacy branded startup cmd not created", not (startup / LEGACY).exists())
        cfg_path = target_cn / "watch.json"
        cfg_ok = False
        if cfg_path.exists():
            try:
                cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
                cfg_ok = (Path(cfg["GameDir"]) == game_cn and cfg.get("ProcName") == DEFAULT_PROC)
            except Exception:
                cfg_ok = False
        record("watch.json keeps CJK game dir intact and carries ProcName", cfg_ok)
        dst_cn = game_cn / "hid.dll"
        record("hid.dll deployed into CJK game dir", dst_cn.exists())
        r = run_exe([exe, "-Status", "-GameDir", game_cn, "-TargetRoot", target_cn, "-StartupDir", startup])
        record("status reports explicit autostart enabled", "\u5df2\u542f\u7528" in r.stdout)

        print("[8] -Watch works through -Config (the startup entry path)")
        log_cn = target_cn / "keepalive.log"
        pcfg = subprocess.Popen(
            [str(target_cn / "keepalive.exe"), "-Watch", "-Config", str(cfg_path)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        procs.append(pcfg)
        record("config watcher started", wait_watch_started(log_cn))
        if robust_unlink(dst_cn):
            ms = wait_for(dst_cn, 5.0)
            if ms is None:
                record("config-driven watcher restores file", False, "timeout")
            else:
                record("config-driven watcher restores file", sha(dst_cn) == sha(target_cn / "hid.dll"),
                       "%.1f ms" % ms)
        else:
            record("config-driven watcher restores file", False, "harness blocked")
        stop(pcfg)

        print("[5] -Status is read-only and does not crash")
        startup_s = work / "Startup_status"
        startup_s.mkdir()
        r = run_exe([exe, "-Status", "-GameDir", game, "-TargetRoot", target, "-StartupDir", startup_s])
        record("status exit 0", r.returncode == 0, "rc=%s" % r.returncode)
        record("status mentions game dir", str(game).lower() in r.stdout.lower())
        record("status reports autostart disabled by default", "\u672a\u542f\u7528\uff08\u9ed8\u8ba4\uff09" in r.stdout)
        record("status wrote nothing into Startup dir", not any(startup_s.iterdir()))

        print("[6] GUI self-test (builds window off-screen; no UI shown)")
        # 让目录探针判定为“有效”，GUI 自检才能走到已找到游戏目录的状态
        (game / "League of Legends.exe").write_bytes(b"")
        r = run_exe([exe, "-Gui", "-GuiSelfTest", "-GameDir", game, "-TargetRoot", target,
                     "-StartupDir", startup_s])
        record("GUI window builds and fills status",
               r.returncode == 0 and "GUI_SELFTEST OK" in r.stdout
               and "\u6709\u6548\uff08\u5df2\u627e\u5230 League of Legends.exe\uff09" in r.stdout
               and "startup=\u672a\u542f\u7528\uff08\u9ed8\u8ba4\uff09" in r.stdout,
               "rc=%s" % r.returncode)
        if r.returncode != 0:
            print(r.stdout[-800:])
            print(r.stderr[-800:])

        print("[10] R2 defaults: -Install writes no autostart; launched watcher exits when no game appears")
        startup10 = work / "Startup10"
        startup10.mkdir()
        # a leftover branded entry from an older version must be cleaned by an upgrade install
        (startup10 / LEGACY).write_text("@echo off\r\nrem legacy\r\n", encoding="ascii")
        game10 = work / "Game10"
        game10.mkdir()
        target10 = work / "target10"
        reg10 = reg_run_snapshot()
        r = run_exe([exe, "-Install", "-GameDir", game10, "-TargetRoot", target10,
                     "-StartupDir", startup10, "-GameWaitMs", "800", "-IntervalMs", "50"])
        record("default install (with launch) exit 0", r.returncode == 0, "rc=%s" % r.returncode)
        record("no startup entry written; legacy branded entry cleaned",
               not any(startup10.iterdir()), "entries=%s" % [p.name for p in startup10.iterdir()])
        record("install/launch touches no Run/RunOnce key", reg_run_snapshot() == reg10)
        log10 = target10 / "keepalive.log"
        ms = wait_log_contains(log10, "NO-GAME-EXIT", 10.0)
        record("launched watcher exits by itself when no game appears", ms is not None,
               ("%.0f ms after launch observed" % ms) if ms is not None else "log=%r" % read_log(log10)[-300:])
        record("NO-GAME-EXIT log names the watched default process",
               "NO-GAME-EXIT" in read_log(log10) and ("proc=" + DEFAULT_PROC) in read_log(log10))
        deadline = time.time() + 5
        while time.time() < deadline and (target10 / "watcher.pid").exists():
            time.sleep(0.05)
        record("watcher.pid removed after auto-exit", not (target10 / "watcher.pid").exists())
        r = run_exe([exe, "-Status", "-GameDir", game10, "-TargetRoot", target10, "-StartupDir", startup10])
        record("status shows watcher not running after auto-exit", "\u672a\u8fd0\u884c" in r.stdout)

        print("[11] R2 on-demand: watcher follows the watched process lifetime")
        dummy = spawn_dummy(work, "R2DummyClient.exe")
        time.sleep(0.2)
        game11 = work / "Game11"
        game11.mkdir()
        target11 = work / "target11"
        run_exe([exe, "-Install", "-GameDir", game11, "-TargetRoot", target11,
                 "-StartupDir", startup, "-NoLaunch"])
        dst11 = game11 / "hid.dll"
        bak11 = target11 / "hid.dll"
        log11 = target11 / "keepalive.log"
        p11 = spawn_watch(target11 / "keepalive.exe", game11, bak11, log11, interval=50,
                          extra=["-ProcName", "R2DummyClient.exe", "-GameWaitMs", "5000"])
        record("watcher [11] started", wait_watch_started(log11))
        ms = wait_log_contains(log11, "GAME-FOUND", 5.0, p11)
        record("watcher detects the running process (GAME-FOUND)", ms is not None,
               ("%.0f ms" % ms) if ms is not None else read_log(log11)[-300:])
        lat11 = replay_latency(dst11, 3, gap=0.1)
        kill_rc = None
        stop(dummy)
        rc11 = wait_proc(p11, 6.0)
        record("watcher exits by itself after the watched process exits", rc11 == 0, "rc=%s" % rc11)
        record("log records GAME-EXIT", "GAME-EXIT" in read_log(log11))
        record("watcher.pid removed after process exit", not (target11 / "watcher.pid").exists())
        if p11.poll() is None:
            stop(p11)
        if dst11.exists():
            robust_unlink(dst11)
        time.sleep(0.5)
        record("no restore after the watcher has exited", not dst11.exists())

        print("[12] R2 startup race: game already running, file deleted before watcher starts")
        game12 = work / "Game12"
        game12.mkdir()
        target12 = work / "target12"
        run_exe([exe, "-Install", "-GameDir", game12, "-TargetRoot", target12,
                 "-StartupDir", startup, "-NoLaunch"])
        dst12 = game12 / "hid.dll"
        bak12 = target12 / "hid.dll"
        robust_unlink(dst12)                      # client wiped it before our watcher came up
        dummy12 = spawn_dummy(work, "R2DummyRace.exe")
        time.sleep(0.2)
        log12 = target12 / "keepalive.log"
        p12 = spawn_watch(target12 / "keepalive.exe", game12, bak12, log12, interval=50,
                          extra=["-ProcName", "R2DummyRace.exe", "-GameWaitMs", "5000"])
        ms = wait_for(dst12, 5.0)
        record("watcher restores the file at startup while the game is running", ms is not None,
               ("%.1f ms" % ms) if ms is not None else "timeout")
        record("watcher still follows the process (GAME-FOUND)",
               wait_log_contains(log12, "GAME-FOUND", 5.0, p12) is not None)
        stop(dummy12)
        rc12 = wait_proc(p12, 6.0)
        record("watcher exits after the process exits (race case)", rc12 == 0, "rc=%s" % rc12)
        if p12.poll() is None:
            stop(p12)

        print("[13] R2: watcher started before the game waits for it, then follows it")
        game13 = work / "Game13"
        game13.mkdir()
        target13 = work / "target13"
        run_exe([exe, "-Install", "-GameDir", game13, "-TargetRoot", target13,
                 "-StartupDir", startup, "-NoLaunch"])
        dst13 = game13 / "hid.dll"
        bak13 = target13 / "hid.dll"
        log13 = target13 / "keepalive.log"
        p13 = spawn_watch(target13 / "keepalive.exe", game13, bak13, log13, interval=50,
                          extra=["-ProcName", "R2DummyLate.exe", "-GameWaitMs", "8000"])
        record("watcher [13] started", wait_watch_started(log13))
        robust_unlink(dst13)
        ms = wait_for(dst13, 5.0)
        record("restore still works while waiting for the game", ms is not None,
               ("%.1f ms" % ms) if ms is not None else "timeout")
        time.sleep(0.5)
        record("watcher still waiting (no NO-GAME-EXIT yet)",
               p13.poll() is None and "NO-GAME-EXIT" not in read_log(log13))
        dummy13 = spawn_dummy(work, "R2DummyLate.exe")
        record("watcher picks up the game that starts later (GAME-FOUND)",
               wait_log_contains(log13, "GAME-FOUND", 5.0, p13) is not None)
        stop(dummy13)
        rc13 = wait_proc(p13, 6.0)
        record("watcher exits after the late-started game exits", rc13 == 0, "rc=%s" % rc13)
        if p13.poll() is None:
            stop(p13)

        print("[14] R2 delete-replay latency with the watched process alive (8 samples)")
        dummy14 = spawn_dummy(work, "R2DummyLat.exe")
        time.sleep(0.2)
        game14 = work / "Game14"
        game14.mkdir()
        target14 = work / "target14"
        run_exe([exe, "-Install", "-GameDir", game14, "-TargetRoot", target14,
                 "-StartupDir", startup, "-NoLaunch"])
        dst14 = game14 / "hid.dll"
        bak14 = target14 / "hid.dll"
        log14 = target14 / "keepalive.log"
        p14 = spawn_watch(target14 / "keepalive.exe", game14, bak14, log14, interval=50,
                          extra=["-ProcName", "R2DummyLat.exe", "-GameWaitMs", "5000"])
        wait_watch_started(log14)
        wait_log_contains(log14, "GAME-FOUND", 5.0, p14)
        lat14 = replay_latency(dst14, 8, gap=0.05)
        stop(dummy14)
        rc14 = wait_proc(p14, 6.0)
        record("watcher [14] exited after process exit", rc14 == 0, "rc=%s" % rc14)
        if p14.poll() is None:
            stop(p14)
        record("all 8 replays restored while process alive", len(lat14) == 8,
               "n=%d" % len(lat14))
        if lat14:
            print("  R2 latency samples (ms): %s" % ", ".join("%.1f" % x for x in lat14))
            print("  R2 mean %.1f ms  max %.1f ms  (R2 baseline exe 1814579c: mean 94.5 ms, range 56.8-106.5 ms)" % (
                sum(lat14) / len(lat14), max(lat14)))

        print("[15] R2 -Persistent (explicit autostart entry only) keeps waiting beyond -GameWaitMs")
        log15 = work / "w15.log"
        p15 = spawn_watch(exe, game14, bak14, log15, interval=50,
                          extra=["-ProcName", "R2DummyAbsent.exe", "-GameWaitMs", "200", "-Persistent"])
        record("persistent watcher started", wait_watch_started(log15))
        time.sleep(0.9)
        record("persistent watcher still waiting after the wait window",
               p15.poll() is None and "NO-GAME-EXIT" not in read_log(log15))
        stop(p15)

        print("[9] -Uninstall stops watcher and removes startup entries / install dir")
        target_u = work / "target_u"
        startup_u = work / "Startup_u"
        startup_u.mkdir()
        (startup_u / LEGACY).write_text("@echo off\r\nrem legacy\r\n", encoding="ascii")
        reg9 = reg_run_snapshot()
        r = run_exe([exe, "-Install", "-InstallStartup", "-GameDir", game, "-TargetRoot", target_u,
                     "-StartupDir", startup_u, "-NoLaunch"])
        record("install -InstallStartup for uninstall test", r.returncode == 0, "rc=%s" % r.returncode)
        record("neutral startup entry written by explicit install", (startup_u / NEUTRAL).exists())
        record("legacy branded entry cleaned on upgrade install", not (startup_u / LEGACY).exists())
        pw = spawn_watch(exe, game, target_u / "hid.dll", target_u / "keepalive.log")
        record("watcher for uninstall started", wait_watch_started(target_u / "keepalive.log"))
        time.sleep(0.2)
        # put a legacy entry back to prove -Uninstall removes both names
        (startup_u / LEGACY).write_text("@echo off\r\nrem legacy\r\n", encoding="ascii")
        r = run_exe([exe, "-Uninstall", "-TargetRoot", target_u, "-StartupDir", startup_u])
        record("uninstall exit 0", r.returncode == 0, "rc=%s" % r.returncode)
        rcw = wait_proc(pw, 5.0)
        record("watcher stopped by stop.flag", rcw is not None and pw.poll() is not None)
        record("neutral startup entry removed", not (startup_u / NEUTRAL).exists())
        record("legacy branded startup entry removed", not (startup_u / LEGACY).exists())
        record("install dir removed", not target_u.exists())
        record("install/uninstall touch no Run/RunOnce key", reg_run_snapshot() == reg9)
        if pw.poll() is None:
            stop(pw)

        if lat:
            print("\n  [2] mean %.1f ms  max %.1f ms" % (sum(lat) / len(lat), max(lat)))
    finally:
        for p in procs:
            stop(p)
        shutil.rmtree(work, ignore_errors=True)

    ok = sum(1 for _, g, _ in results if g)
    print()
    print("pass=%d fail=%d" % (ok, len(results) - ok))
    if ok == len(results):
        print("VERDICT: PASS - single-file keepalive exe works end to end (R2 defaults included).")
        return 0
    print("VERDICT: FAIL")
    for n, g, d in results:
        if not g:
            print("  - %s (%s)" % (n, d))
    return 1


if __name__ == "__main__":
    sys.exit(main())
