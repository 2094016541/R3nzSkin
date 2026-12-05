"""verify_ref_sigs.py -- check reference-tool signatures against a real report.

WHAT THIS ANSWERS
    The reference tool (LOL动态特效换肤16.23.exe) embeds exactly five signature
    strings. We need to know, for the CN client build we actually target, which
    of them resolve. Our own report (artifacts/r3nz_sig_20261205_1548.log)
    already lists, for every one of OUR patterns, the hit count and the raw
    bytes at each hit. So we can cross-check by matching the reference pattern
    shape (with wildcards expanded) against those recorded byte dumps.

    But that only covers patterns we already search. For a pattern we do NOT
    search, the report has no row -- so this script does two things:

      1. For each reference signature, report whether our report contains a row
         for an identical/near-identical pattern, and what its hit count was.
      2. Expand wildcards and try to match the recorded "bytes:" context lines
         of OTHER signatures, to see whether the reference pattern occurs near
         a location we already found (that is how SIG_PLAYER and
         SIG_CHARID/CHAMPIONMGR usually sit relative to each other).

USAGE
    python tools/sigcheck/verify_ref_sigs.py <report> [<report2> ...]
"""

import os
import re
import sys

REPO = r"C:\Users\wang\Desktop\R3nzSkin"

# Exactly the five strings found in the reference tool, in table order.
REF_SIGS = [
    ("REF_SIG_A_player_like", "48 8B 3D ? ? ? ? 48 85 FF 74 15 48 81 C7"),
    ("REF_SIG_B_chardatastack", "48 8D 8D ? ? 00 00 44 8B 8C 24 ? ? 00 00"),
    ("REF_SIG_C_datastack_upd", "88 54 24 10 55 53 56 57 41 54 41 55 41 56 41"),
    ("REF_SIG_D_call8b", "E8 ? ? ? ? 8B ? 34 45 33 C9"),
    ("REF_SIG_E_swapchain", "48 8D BB ? ? ? ? C6 83 ? ? ? ? ? 0F 84"),
]

# Our own patterns, for name->pattern mapping so we can spot duplicates.
OURS = {
    "SIG_GAMECLIENT": "48 8B 05 ? ? ? ? 4C 8B FA 83 78 0C 02",
    "SIG_PLAYER": "48 8B 3D ? ? ? ? 48 3B CF",
    "SIG_HEROLIST": "48 8B 05 ? ? ? ? 48 8B 78 08 8B 40 10 4C 8D 3C C7 49 3B FF",
    "SIG_CHAMPIONMGR": "48 8B 0D ? ? ? ? 48 69 D0 ? ? 00 00 48 8B 05",
    "SIG_MINIONLIST": "48 8B 0D ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? 48 8B C8 48 8B 10",
    "SIG_TURRETLIST": "48 8B 1D ? ? ? ? 48 8B 5B 28 48 85 DB",
    "SIG_G_WINDOW": "48 8B 0D ? ? ? ? FF 15 ? ? ? ? 48 8B 05 ? ? ? ?",
    "SIG_CHARDATASTACK": "48 8D 8D ? ? 00 00 44 8B 8C 24 ? ? 00 00",
    "SIG_SKINID": "40 38 BB ? ? 00 00 0F 85 ? ? 00 00 66 C7 83 ? ? ? ? ? ? 0F 31 48 C1 E2 20 4C 8D 83 ? ? 00 00 48 0B C2 44 8B CF 48 89 44 24 38 8B D7",
    "SIG_SWAPCHAIN": "48 8D BB ? ? ? ? C6 83 ? ? ? ? ? 0F 84",
    "SIG_DATASTACK_PUSH": "E8 ? ? ? ? 48 8D 8D ? ? 00 00 E8 ? ? ? ? 48 85 C0 74 ? 48 85 ED",
    "SIG_DATASTACK_UPDATE": "88 54 24 10 53 55 56 57 41 54 41 55 41 56 41",
    "SIG_MATREGISTRY": "E8 ? ? ? ? 8B 57 44",
    "SIG_TRANSLATESTR": "E8 ? ? ? ? 0F 57 DB 4C 8B C0 F3 0F 5A DE",
    "SIG_GOLDREDIRECT": "E8 ? ? ? ? 4C 3B F8 0F 94 C0",
}


def pat_to_regex(pat: str) -> bytes:
    """'48 8B ? ? 4C' -> b'\\x48\\x8b..\\x4c'"""
    out = bytearray()
    for tok in pat.split():
        if tok == "?":
            out.append(0x2E)  # any single byte ('.')
        else:
            out.extend(b"\\x" + tok.encode())
    return bytes(out)


def parse_report(path):
    """Return {sig_name: {'resolved':int,'hits':int,'ctx':[bytes,...]}}."""
    txt = open(path, encoding="utf-8", errors="replace").read()
    out = {}
    cur = None
    for line in txt.splitlines():
        m = re.match(r"\[(SIG_\w+)\].*resolved=(\d)", line)
        if m:
            cur = m.group(1)
            out[cur] = {"resolved": int(m.group(2)), "hits": 0, "ctx": []}
            continue
        if cur is None:
            continue
        hm = re.search(r"pattern\s+\"([^\"]+)\"\s+hits=(\d+)", line)
        if hm:
            out[cur]["pattern"] = hm.group(1)
            out[cur]["hits"] = int(hm.group(2))
            continue
        cm = re.search(r"bytes:(.*)", line)
        if cm:
            toks = cm.group(1).replace("|", " ").split()
            raw = bytearray()
            for t in toks:
                if t == "??":
                    raw.append(0x3F)  # placeholder, not real data
                else:
                    try:
                        raw.append(int(t, 16))
                    except ValueError:
                        raw.append(0x3F)
            out[cur]["ctx"].append(bytes(raw))
    return out


def main(argv):
    reports = argv[1:]
    if not reports:
        print("usage: verify_ref_sigs.py <report> [report2 ...]")
        return 1

    merged = {}
    for r in reports:
        if not os.path.exists(r):
            print(f"skip missing: {r}")
            continue
        d = parse_report(r)
        for k, v in d.items():
            if k not in merged or v["hits"] > merged[k]["hits"]:
                merged[k] = v
        print(f"parsed {r}: {len(d)} signatures")

    print("\n=== reference signatures vs our catalogue ===")
    for label, pat in REF_SIGS:
        same = [n for n, p in OURS.items() if p == pat]
        near = [n for n, p in OURS.items()
                if p.split()[:3] == pat.split()[:3] and p != pat]
        hitinfo = ""
        if same:
            s = merged.get(same[0])
            if s:
                hitinfo = f"  -> our report: hits={s['hits']} resolved={s['resolved']}"
        print(f"\n{label}")
        print(f"  pattern : {pat}")
        if same:
            print(f"  IDENTICAL to ours: {same[0]}{hitinfo}")
        elif near:
            for n in near:
                s = merged.get(n, {})
                print(f"  SHARES PREFIX with ours: {n}"
                      f" (ours hits={s.get('hits','?')} resolved={s.get('resolved','?')})")
                print(f"    ours: {OURS[n]}")
        else:
            print("  NOT in our catalogue (new signature)")

    print("\n=== does the reference pattern appear in recorded byte dumps? ===")
    for label, pat in REF_SIGS:
        rx = re.compile(pat_to_regex(pat))
        found = []
        for name, info in merged.items():
            for ctx in info.get("ctx", []):
                if rx.search(ctx):
                    found.append(name)
        if found:
            print(f"  {label}: appears inside dump of {found}")
        else:
            print(f"  {label}: no occurrence in recorded dumps")

    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
