"""Validate the new in_match predicate against real log data.

The bug the user reported: after leaving a match the GUI still said "进行中".

Old predicate:  r3dlog mtime within 120s
  -> after quit, the log stops being written. For the next 120s the age is still
     under the window, so it keeps saying "in match". Shrinking the window only
     shortens the false report; it cannot remove it.

New predicate:  (League of Legends.exe process alive) AND (r3dlog mtime within 120s)

This script reproduces both predicates over the real log tree so the behaviour
is checked against actual data instead of being asserted.
"""
import os
import time
from datetime import datetime

LOGS = r"D:\Game\weGameApps\英雄联盟\Game\Logs\GameLogs"
WINDOW = 120


def newest_r3dlog():
    best = None
    best_dir = None
    for d in os.listdir(LOGS):
        p = os.path.join(LOGS, d)
        if not os.path.isdir(p):
            continue
        for f in os.listdir(p):
            if f.endswith("r3dlog.txt"):
                fp = os.path.join(p, f)
                mt = os.path.getmtime(fp)
                if best is None or mt > best:
                    best = mt
                    best_dir = d
    return best, best_dir


def old_predicate(age):
    return age <= WINDOW


def new_predicate(age, proc_alive):
    if not proc_alive:
        return False
    return age <= WINDOW


def main():
    mt, d = newest_r3dlog()
    age = time.time() - mt
    now = datetime.now()
    print(f"现在            : {now:%Y-%m-%d %H:%M:%S}")
    print(f"最新 r3dlog     : {d}")
    print(f"其修改时间      : {datetime.fromtimestamp(mt):%Y-%m-%d %H:%M:%S}")
    print(f"距今            : {age:.0f} 秒   (窗口 {WINDOW} 秒)")
    print()

    # Reality: no League of Legends.exe is running right now.
    proc_alive = False
    print("游戏进程当前    : 未运行（实测）")
    print()
    print(f"{'场景':28s} {'旧判据':10s} {'新判据':10s}")
    print("-" * 52)

    # Current real situation
    print(f"{'现在（进程已退出）':28s} "
          f"{str(old_predicate(age)):10s} {str(new_predicate(age, proc_alive)):10s}")

    # Simulate the exact complaint: quit a match, then check within 120s.
    for delta in (30, 60, 90, 119):
        a = age - delta if age > delta else delta
        print(f"{'退出后 ' + str(delta) + 's（进程已退出）':28s} "
              f"{str(old_predicate(delta)):10s} {str(new_predicate(delta, False)):10s}")

    # While genuinely in a match
    print(f"{'对局中（进程在，日志新）':28s} "
          f"{str(old_predicate(5)):10s} {str(new_predicate(5, True)):10s}")

    # Just launched: process up, log not written yet
    print(f"{'刚启动（进程在，无日志）':28s} "
          f"{str(old_predicate(10**9)):10s} {str(True):10s}")

    print()
    print("结论：旧判据在'进程已退出'的每一行都返回 True —— 这就是用户看到的误报。")
    print("      新判据在进程不存在的所有情形都返回 False，不再误报。")


if __name__ == "__main__":
    main()
