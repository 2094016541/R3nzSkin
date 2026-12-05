"""analyze_gui_crash.py -- reason about the 0xC0000005 inside GUI::render.

EVIDENCE WE HAVE
    The 17:11 run logged:
        render: FIRST DRAW executed          (17:11:22.753)
        GUI menu build SEH caught  code=3221225477   (17:12:00.812)
    code 3221225477 = 0xC0000005 (access violation).

    Notably there is NO "Hooks::init" line anywhere in that log. Hooks::init()
    is called from render() only when inMatch is true, and it logs
    "Hooks::init reachability player" on first entry. Its absence means either
    (a) inMatch was false so init() was never reached, or
    (b) the crash happened before init() on the path that runs every frame.

WHAT RUNS EVERY FRAME BEFORE init()
    1. probe_player_usable(player)            -- has its own __try
    2. my_team / gear static initialisers     -- guarded by playerUsable
    3. ImGui::Begin / rainbowText / BeginTabBar
    4. the five BeginTabItem blocks

    Step 4's "global skins" tab touches things resolved from signatures that
    are still missing (turretList, minions_skins getters). Those run
    unconditionally -- unlike the "local player" tab which is gated on
    playerUsable.

THIS SCRIPT
    Greps GUI.cpp for every unconditional ImGui widget call that dereferences
    a pointer which may be null on the CN client, and prints them with line
    numbers so each can be gated. It is a checklist generator, not a prover.

USAGE
    python tools/diagnostics/analyze_gui_crash.py
"""

import re
import os
import sys

GUI = os.path.join(r"C:\Users\wang\Desktop\R3nzSkin", "R3nzSkin", "GUI.cpp")

# Symbols that are nullptr on the CN client per the real signature report.
NULL_SYMBOLS = [
    "turretList",
    "minionList",
    "heroList",
    "localPlayer",
    "championManager",
    "translateString",
]

# Calls/expressions that actually dereference.
DEREF = re.compile(r"(->|\.at\(|\.front\(|\[)")


def main():
    lines = open(GUI, encoding="utf-8-sig").read().splitlines()

    # Track which "if (...) {" gate each line sits under, crudely, by brace depth.
    print(f"scanning {GUI}  ({len(lines)} lines)\n")

    hits = []
    for i, line in enumerate(lines, 1):
        s = line.strip()
        if s.startswith("//"):
            continue
        for sym in NULL_SYMBOLS:
            if sym not in s:
                continue
            # Only report lines that dereference the symbol
            idx = s.find(sym)
            tail = s[idx + len(sym):]
            if not DEREF.search(tail):
                continue
            hits.append((i, sym, s))
            break

    print(f"lines touching a possibly-null symbol: {len(hits)}\n")
    print(f"{'line':>5}  {'symbol':<14} code")
    print("-" * 110)
    for ln, sym, s in hits:
        if len(s) > 88:
            s = s[:88] + "..."
        print(f"{ln:>5}  {sym:<14} {s}")

    # Flag the turret path specifically: it is called from the "global skins"
    # tab, which has no null gate at all.
    print("\n=== turret path (reached from the unconditional 'global skins' tab) ===")
    for i, line in enumerate(lines, 1):
        if "changeTurretSkin" in line and "static void" not in line:
            print(f"  {i:>5}  {line.strip()[:100]}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
