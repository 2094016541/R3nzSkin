"""Compare on-disk bytes against the runtime bytes recorded in r3nz_sig.log.

If they differ, the exe is decrypted at load time and any static derivation from
the file is invalid -- the offset must be measured inside the process instead.
"""
import struct
import sys
from pathlib import Path

EXE = Path(r"D:\Game\weGameApps\英雄联盟\Game\League of Legends.exe")

# rva -> expected runtime bytes (copied from the live signature report)
CHECKS = {
    0x2214D0: "88 54 24 10 55 53 56 57 41 54 41 55 41 56 41",  # SIG_DATASTACK_UPDATE
    0x22810C: "48 8B 3D 45 AF AE 01 48 85 FF 74 15 48 81 C7 C0",  # SIG_PLAYER
}


def sections(data):
    e = struct.unpack_from("<I", data, 0x3C)[0]
    coff = e + 4
    nsec, = struct.unpack_from("<H", data, coff + 2)
    optsz, = struct.unpack_from("<H", data, coff + 16)
    sec = coff + 20 + optsz
    out = []
    for i in range(nsec):
        o = sec + i * 40
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, o + 8)
        out.append((vaddr, vsize, rawptr, rawsize))
    return out


def main():
    data = EXE.read_bytes()
    secs = sections(data)
    for rva, expected in CHECKS.items():
        want = bytes(int(x, 16) for x in expected.split())
        off = None
        for vaddr, vsize, rawptr, rawsize in secs:
            if vaddr <= rva < vaddr + rawsize:
                off = rawptr + (rva - vaddr)
                break
        if off is None:
            print(f"rva 0x{rva:X}: does not map")
            continue
        got = data[off:off + len(want)]
        same = got == want
        print(f"rva 0x{rva:X}")
        print(f"  expected(mem) {want.hex(' ')}")
        print(f"  on-disk       {got.hex(' ')}")
        print(f"  identical     {same}")
        if not same:
            diff = sum(1 for a, b in zip(got, want) if a != b)
            print(f"  differing bytes {diff}/{len(want)}")
        print()


if __name__ == "__main__":
    sys.exit(main())
