"""sig_player_scan.py -- find the CN equivalent of SIG_PLAYER from a runtime dump.

WHY
    The real-game signature report (artifacts/r3nz_sig_20261205_1548.log) shows:

        [SIG_PLAYER] resolved=0  hits=0
        pattern "48 8B 3D ? ? ? ? 48 3B CF"

    With localPlayer == nullptr every skin write is skipped, which is exactly
    the reported symptom ("global skins and hotkeys do not change any skin").

    The overseas pattern encodes:   mov rdi, [rip+disp]  ;  cmp rcx, rdi
    i.e. "load a global pointer into rdi, then compare rcx against it".
    The CN build very likely still performs that comparison, but with a
    different destination register and/or trailing bytes.

WHAT THIS DOES
    The in-process report already dumps, for the GameClient probe, every
    `48 8B <modrm> <disp32>` global read with its slot RVA, the pointer value,
    the +0xC field and the reference count (r3nz_gc_*.txt).

    This script cross-references that slot list against the report to rank
    candidates for "the player global", using structural facts only:

      * the slot must hold a HEAP pointer (flag H) -- the player object is
        allocated, not inside the module image
      * the slot should be referenced few times but consistently
      * +0xC on the pointed object should be a small enum (0..5)

    It prints a ranked shortlist with the exact RVA to try, so the next
    real run can validate by observation instead of guesswork.
"""

import re
import sys
import os
from collections import defaultdict

REPO = r"C:\Users\wang\Desktop\R3nzSkin"
SIG = os.path.join(REPO, "artifacts", "r3nz_sig_20261205_1548.log")
TEMP = os.path.join(os.environ["LOCALAPPDATA"], "Temp")
GC = os.path.join(TEMP, "r3nz_gc_k1.txt")


def parse_probe(path):
    """r3nz_gc_k1.txt lines:  <slotRva> <+0C value> <ptr> <refs> <flags>"""
    rows = []
    if not os.path.exists(path):
        return rows
    for line in open(path, encoding="utf-8", errors="replace"):
        parts = line.split()
        if len(parts) < 5:
            continue
        try:
            rva = int(parts[0], 16)
            field0c = int(parts[1])
            ptr = int(parts[2], 16)
            refs = int(parts[3])
        except ValueError:
            continue
        flags = parts[4]
        rows.append({
            "rva": rva, "f0c": field0c, "ptr": ptr, "refs": refs,
            "heap": "H" in flags, "inrange": "R" in flags,
        })
    return rows


def parse_resolved_slots(path):
    """Slots the report already assigned to a known signature."""
    known = {}
    if not os.path.exists(path):
        return known
    txt = open(path, encoding="utf-8", errors="replace").read()
    # [SIG_NAME] ... resolved=1\n  offset=0x... [abs=0x...]
    for m in re.finditer(r"\[(SIG_\w+)\][^\n]*resolved=(\d)\s*\n\s*offset=0x([0-9A-Fa-f]+)", txt):
        name, resolved, off = m.group(1), m.group(2), int(m.group(3), 16)
        if resolved == "1" and off:
            base = 0x140000000
            known[off - base if off >= base else off] = name
    return known


def main():
    rows = parse_probe(GC)
    known = parse_resolved_slots(SIG)

    print(f"probe slots            : {len(rows)}")
    print(f"already-assigned slots : {len(known)}")
    for rva, name in sorted(known.items()):
        print(f"  0x{rva:08X}  {name}")

    # Candidates: heap-backed, +0xC is a small enum, and not already claimed.
    cand = [r for r in rows
            if r["heap"] and 0 <= r["f0c"] <= 5 and r["rva"] not in known]

    # Rank: prefer slots referenced a moderate number of times (a player global
    # is read in many places but not as hot as the swapchain/material registry),
    # and prefer +0xC == 0 or 1 (out-of-match / loading) over larger values.
    def score(r):
        return (
            -abs(r["refs"] - 8),      # prefer ~8 references
            r["f0c"],                 # smaller enum first
            -r["refs"],
        )

    cand.sort(key=score)

    print(f"\ncandidate slots (heap, +0C in 0..5, unassigned): {len(cand)}")
    print(f"{'RVA':>12}  {'+0C':>3}  {'refs':>4}  {'ptr':>14}")
    for r in cand[:40]:
        print(f"  0x{r['rva']:08X}  {r['f0c']:>3}  {r['refs']:>4}  0x{r['ptr']:012X}")

    print()
    print("NOTE: this is a SHORTLIST, not a verdict. The player global can only")
    print("be confirmed by observing that skin writes to it survive and are")
    print("visible in-game -- per project rule, host-side results never stand in")
    print("for the real game.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
