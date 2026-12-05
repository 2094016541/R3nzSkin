#!/usr/bin/env python3
"""pe_exports.py -- print the export table of a PE file without any MSVC tooling.

Why this exists:
    dumpbin /exports needs a vcvars environment. Verification steps in this
    project must run from a plain shell, so the export check is done here in
    pure Python (stdlib only, no pefile dependency).

Usage:
    python pe_exports.py <path-to-dll-or-exe> [--forwarders] [--count]

Exit codes:
    0  exports parsed (also when the file simply has none)
    2  file missing or not a PE
"""

import struct
import sys


def parse_exports(path):
    with open(path, "rb") as fh:
        data = fh.read()

    if len(data) < 0x40 or data[:2] != b"MZ":
        raise ValueError("not a PE (no MZ header)")

    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        raise ValueError("not a PE (no PE signature)")

    coff = e_lfanew + 4
    machine, nsec, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", data, coff)
    opt = coff + 20

    magic = struct.unpack_from("<H", data, opt)[0]
    is_pe32_plus = magic == 0x20B

    # data directory 0 = export table; its offset inside the optional header
    # is 112 for PE32+ and 96 for PE32.
    dd_off = opt + (112 if is_pe32_plus else 96)
    exp_rva, exp_size = struct.unpack_from("<II", data, dd_off)

    sections = []
    sec_off = opt + opt_size
    for i in range(nsec):
        base = sec_off + i * 40
        name = data[base:base + 8].rstrip(b"\0").decode("latin-1")
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, base + 8)
        sections.append((name, vaddr, max(vsize, rawsize), rawptr))

    def rva_to_off(rva):
        for _, vaddr, size, rawptr in sections:
            if vaddr <= rva < vaddr + size:
                return rawptr + (rva - vaddr)
        return None

    if exp_rva == 0:
        return [], {}

    exp_off = rva_to_off(exp_rva)
    if exp_off is None:
        return [], {}

    (_, _, _, _, name_rva, base_ord, nfunc, nname,
     afunc, aname, aord) = struct.unpack_from("<IIHHIIIIIII", data, exp_off)

    funcs_off = rva_to_off(afunc)
    names_off = rva_to_off(aname)
    ords_off = rva_to_off(aord)

    entries = []
    for i in range(nname):
        nrva = struct.unpack_from("<I", data, names_off + i * 4)[0]
        noff = rva_to_off(nrva)
        if noff is None:
            continue
        end = data.index(b"\0", noff)
        fname = data[noff:end].decode("latin-1")
        ordi = struct.unpack_from("<H", data, ords_off + i * 2)[0]
        frva = struct.unpack_from("<I", data, funcs_off + ordi * 4)[0]
        fwd = None
        if exp_rva <= frva < exp_rva + exp_size:
            foff = rva_to_off(frva)
            if foff is not None:
                fend = data.index(b"\0", foff)
                fwd = data[foff:fend].decode("latin-1")
        entries.append((base_ord + ordi, fname, frva, fwd))

    entries.sort()
    return entries, {"machine": machine, "nfunc": nfunc, "nname": nname,
                     "base_ord": base_ord, "dll_name_rva": name_rva}


def main(argv):
    if len(argv) < 2:
        print("usage: pe_exports.py <pe-file> [--forwarders] [--count]")
        return 1

    path = argv[1]
    want_fwd = "--forwarders" in argv
    count_only = "--count" in argv

    try:
        entries, meta = parse_exports(path)
    except (OSError, ValueError, struct.error) as exc:
        print(f"ERROR: {exc}")
        return 2

    if count_only:
        fwd_n = sum(1 for e in entries if e[3])
        print(f"exports={len(entries)} forwarders={fwd_n}")
        return 0

    for ordn, name, rva, fwd in entries:
        if fwd and not want_fwd:
            continue
        suffix = f"  -> {fwd}" if fwd else ""
        print(f"{ordn:5d}  0x{rva:08X}  {name}{suffix}")

    fwd_n = sum(1 for e in entries if e[3])
    print(f"\ntotal={len(entries)} forwarders={fwd_n} direct={len(entries) - fwd_n}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
