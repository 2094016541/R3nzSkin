"""Diff GameClient probe snapshots to find the slot that becomes GameClient.

Snapshot line format (v2.8.0.0+):
    <slotRva_hex> <value_at_ptr+0x0C> <ptr_hex> <flags>
where flags is M (ptr inside module) or H (heap), optionally followed by R
(value falls in the GGameState enum range 0..5).

Two independent criteria, either can identify GameClient:

  A. STATE:   +0x0C transitions 0 (LoadingScreen) -> 2 (Running)
              Strongest signal, but requires a snapshot taken mid-match.

  B. POINTER: the stored pointer changes between snapshots.
              GameClient is created/recreated as the game loads. Most other
              singletons keep the same address for the whole process.

B is the fallback when the sampling window missed the actual match start.

Older two-column snapshots (r3nz_gc_t3/t20, k1/k2 from v2.7) are still parsed;
they simply have no pointer column, so criterion B is skipped for them.
"""
import os
import re
import sys
from collections import defaultdict

# 2-col: 0xRVA value          |  4-col: 0xRVA value ptr flags
LINE = re.compile(r"^0x([0-9A-Fa-f]+)\s+(-?\d+)(?:\s+0x([0-9A-Fa-f]+))?(?:\s+(\S+))?\s*$")


def temp_dir():
    """Real user TEMP (sandboxed shells may redirect TEMP elsewhere)."""
    local = os.environ.get("LOCALAPPDATA")
    if local:
        candidate = os.path.join(local, "Temp")
        if os.path.isdir(candidate):
            return candidate
    return os.environ.get("TEMP", ".")


def load(path):
    """Return {slot_rva: (value, ptr_or_None)}."""
    out = {}
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            m = LINE.match(line.strip())
            if not m:
                continue
            slot = int(m.group(1), 16)
            val = int(m.group(2))
            ptr = int(m.group(3), 16) if m.group(3) else None
            out[slot] = (val, ptr)
    return out


def collect(directory):
    files = []
    for name in os.listdir(directory):
        m = re.match(r"r3nz_gc_k(\d+)\.txt$", name)
        if m:
            files.append((int(m.group(1)), os.path.join(directory, name)))
    files.sort()
    return files


def main():
    directory = sys.argv[1] if len(sys.argv) > 1 else temp_dir()
    snaps = collect(directory)

    if not snaps:
        print(f"在 {directory} 下没找到 r3nz_gc_k*.txt 快照。")
        print("确认：")
        print("  1. 游戏目录里的 hid.dll 是 v2.8.0.0 或更高")
        print("  2. 游戏进程活了至少 60 秒（第一份快照在 60 秒时写出）")
        return 1

    print(f"找到 {len(snaps)} 份快照（目录：{directory}）\n")
    data = []
    for seq, path in snaps:
        d = load(path)
        data.append((seq, d))
        dist = defaultdict(int)
        has_ptr = False
        for val, ptr in d.values():
            dist[val] += 1
            if ptr is not None:
                has_ptr = True
        dist_s = " ".join(f"+0C={k}:{v}" for k, v in sorted(dist.items()))
        print(f"  k{seq:<3d} 槽位={len(d):4d}  {dist_s}"
              f"{'  (含指针)' if has_ptr else '  (仅值)'}")

    # ---- 判据 A：状态变成 2 ----
    print("\n=== 判据 A：曾经出现 +0C == 2 (Running) ===")
    timelines = defaultdict(list)
    for seq, d in data:
        for slot, (val, _ptr) in d.items():
            timelines[slot].append((seq, val))

    hit_a = {s: t for s, t in timelines.items() if any(v == 2 for _q, v in t)}
    if hit_a:
        for slot in sorted(hit_a):
            print("  0x%X   %s" % (slot,
                  " -> ".join(f"k{q}:{v}" for q, v in hit_a[slot])))
        print("\n  以上是从 0 跳到 2 的槽位 —— 它就是 GameClient。")
    else:
        print("  没有。所有快照都不在对局中，或 +0C 不是 game_state 的偏移。")

    # ---- 判据 B：指针发生变化 ----
    print("\n=== 判据 B：槽位指针发生过变化（GameClient 会在加载时重建）===")
    ptr_seq = defaultdict(list)
    for seq, d in data:
        for slot, (_val, ptr) in d.items():
            if ptr is not None:
                ptr_seq[slot].append((seq, ptr))

    hit_b = []
    for slot, seqs in ptr_seq.items():
        uniq = {p for _q, p in seqs}
        if len(uniq) > 1:
            hit_b.append((slot, seqs))

    if hit_b:
        for slot, seqs in sorted(hit_b)[:40]:
            shown = " -> ".join(f"k{q}:0x{p:X}" for q, p in seqs[:6])
            print(f"  0x{slot:X}   {shown}")
        print(f"\n  共 {len(hit_b)} 个槽位的指针发生了变化。")
        print("  若判据 A 无结果，优先在这份名单里找 —— 尤其是第一次变化")
        print("  发生在'加载界面 -> 对局'那个时间点的槽位。")
    else:
        print("  无（或快照不含指针列，即 v2.7 及更早格式）。")

    # ---- 汇总建议 ----
    print("\n=== 结论 ===")
    if hit_a:
        print("  找到了。把上面标出的槽位 RVA 填进 offsets::global::GameClient。")
    elif hit_b:
        print("  判据 A 未命中，但指针变化名单有候选。下一步：")
        print("  进对局后**再等 3 分钟**，让快照覆盖到对局中，然后重跑本脚本。")
    else:
        print("  两种判据都没有结果。可能全程不在对局中。")
        print("  请确认：进训练模式后真的看到小兵/技能栏，并保持 3 分钟以上。")

    return 0


if __name__ == "__main__":
    sys.exit(main())
