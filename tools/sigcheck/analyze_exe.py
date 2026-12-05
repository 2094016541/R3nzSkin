"""Analyse League of Legends.exe PE structure and signature presence.

Purpose: the in-game signature report shows 8 patterns with hits=0 and 5 with
hits=1-but-unresolved. Before concluding "signatures are wrong", rule out two
structural causes:

  1. The section table is abnormal (ACE packer) -> code is not where we scan.
  2. The patterns are absent from the on-disk image entirely.

We compare the on-disk .text against the in-memory image expectation later; here
we only establish what the file itself contains.
"""
import struct
import sys

EXE = r"D:\Game\weGameApps\英雄联盟\Game\League of Legends.exe"

# Patterns taken verbatim from R3nzSkin/memory.hpp
PATTERNS = {
    "SIG_GAMECLIENT":      "48 8B 05 ? ? ? ? 4C 8B FA 83 78 0C 02",
    "SIG_PLAYER":          "48 8B 3D ? ? ? ? 48 3B CF",
    "SIG_HEROLIST":        "48 8B 05 ? ? ? ? 48 8B 78 08 8B 40 10 4C 8D 3C C7 49 3B FF",
    "SIG_CHAMPIONMGR":     "48 8B 0D ? ? ? ? 48 69 D0 ? ? 00 00 48 8B 05",
    "SIG_MINIONLIST":      "48 8B 0D ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? 48 8B C8 48 8B 10",
    "SIG_TURRETLIST":      "48 8B 1D ? ? ? ? 48 8B 5B 28 48 85 DB",
    "SIG_G_WINDOW":        "48 8B 0D ? ? ? ? FF 15 ? ? ? ? 48 8B 05 ? ? ? ?",
    "SIG_CHARDATASTACK":   "48 8D 8D ? ? 00 00 44 8B 8C 24 ? ? 00 00",
    "SIG_SKINID":          "40 38 BB ? ? 00 00 0F 85 ? ? 00 00 66 C7 83 ? ? ? ? ? ? 0F 31 48 C1 E2 20 4C 8D 83 ? ? 00 00 48 0B C2 44 8B CF 48 89 44 24 38 8B D7",
    "SIG_SWAPCHAIN":       "48 8D BB ? ? ? ? C6 83 ? ? ? ? ? 0F 84",
    "SIG_DATASTACK_PUSH":  "E8 ? ? ? ? 48 8D 8D ? ? 00 00 E8 ? ? ? ? 48 85 C0 74 ? 48 85 ED",
    "SIG_DATASTACK_UPDATE":"88 54 24 10 53 55 56 57 41 54 41 55 41 56 41",
    "SIG_MATREGISTRY":     "E8 ? ? ? ? 8B 57 44",
    "SIG_TRANSLATESTR":    "E8 ? ? ? ? 0F 57 DB 4C 8B C0 F3 0F 5A DE",
    "SIG_GOLDREDIRECT":    "E8 ? ? ? ? 4C 3B F8 0F 94 C0",
}


def parse_pe(data):
    if data[:2] != b"MZ":
        sys.exit("not MZ")
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        sys.exit("not PE")
    coff = e_lfanew + 4
    num_sec, = struct.unpack_from("<H", data, coff + 2)
    opt_size, = struct.unpack_from("<H", data, coff + 16)
    opt = coff + 20
    magic, = struct.unpack_from("<H", data, opt)
    image_base = struct.unpack_from("<Q", data, opt + 24)[0] if magic == 0x20B \
        else struct.unpack_from("<I", data, opt + 28)[0]
    size_of_image, = struct.unpack_from("<I", data, opt + 56)
    entry, = struct.unpack_from("<I", data, opt + 16)
    sec_off = opt + opt_size
    secs = []
    for i in range(num_sec):
        o = sec_off + i * 40
        name = data[o:o + 8].rstrip(b"\0").decode("latin1", "replace")
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, o + 8)
        chars, = struct.unpack_from("<I", data, o + 36)
        secs.append(dict(name=name, vsize=vsize, vaddr=vaddr,
                         rawsize=rawsize, rawptr=rawptr, chars=chars))
    return dict(image_base=image_base, size_of_image=size_of_image,
                entry=entry, secs=secs)


def to_pattern_bytes(sig):
    out = []
    for tok in sig.split():
        out.append(None if tok == "?" else int(tok, 16))
    return out


def find_all(hay, pat):
    """Linear scan; wildcards are None."""
    n, m = len(hay), len(pat)
    hits = []
    for i in range(0, n - m + 1):
        j = 0
        while j < m:
            p = pat[j]
            if p is not None and hay[i + j] != p:
                break
            j += 1
        if j == m:
            hits.append(i)
            if len(hits) >= 8:
                break
    return hits


def main():
    data = open(EXE, "rb").read()
    pe = parse_pe(data)

    print(f"file size      : {len(data):,} (0x{len(data):X})")
    print(f"image base     : 0x{pe['image_base']:X}")
    print(f"size of image  : 0x{pe['size_of_image']:X} ({pe['size_of_image']:,})")
    print(f"entry RVA      : 0x{pe['entry']:X}")
    print()
    print("sections:")
    print(f"  {'name':10s} {'vaddr':>10s} {'vsize':>10s} {'rawsize':>10s} {'rawptr':>10s}  flags")
    code_like_total = 0
    for s in pe["secs"]:
        flags = []
        if s["chars"] & 0x20000000:
            flags.append("X")
        if s["chars"] & 0x00000020:
            flags.append("CODE")
        if s["chars"] & 0x80000000:
            flags.append("W")
        if s["chars"] & 0x40000000:
            flags.append("R")
        if flags:
            code_like_total += 1
        print(f"  {s['name']:10s} 0x{s['vaddr']:08X} 0x{s['vsize']:08X} "
              f"0x{s['rawsize']:08X} 0x{s['rawptr']:08X}  {'|'.join(flags)}")

    # Which sections does the tool actually scan? (X or CODE)
    scanned = [s for s in pe["secs"]
               if (s["chars"] & 0x20000000) or (s["chars"] & 0x00000020)]
    print()
    print("sections the tool scans (X or CODE):",
          ", ".join(s["name"] for s in scanned))
    print()

    print("pattern presence on disk (scanning only X/CODE sections, like the tool):")
    for name, sig in PATTERNS.items():
        pat = to_pattern_bytes(sig)
        total = []
        for s in scanned:
            if s["rawptr"] == 0 or s["rawsize"] == 0:
                continue
            chunk = data[s["rawptr"]:s["rawptr"] + s["rawsize"]]
            for off in find_all(chunk, pat):
                total.append(s["vaddr"] + off)
        hits = f"{len(total)}" if total else "0"
        locs = " ".join(f"0x{h:X}" for h in total[:3])
        print(f"  {name:22s} disk_hits={hits:>2s}  {locs}")


if __name__ == "__main__":
    main()
