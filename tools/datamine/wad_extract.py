"""wad_extract.py -- read the League WAD v3 container properly.

WHY A REAL PARSER
    The naive "scan for plain JSON" approach found nothing: every payload in
    these WADs is zstd-compressed. Python 3.14 ships `compression.zstd`, so we
    can decompress properly instead of guessing.

CONTAINER LAYOUT (WAD v3, magic "RW" 03 04)
    header:
        0x00  char[2]  "RW"
        0x02  u8       major (3)
        0x03  u8       minor (4)
        0x04  u8       name_len
        0x05  char[]   name          (name_len bytes)
        then  u32      toc_offset
        then  u32      toc_entry_size  (always 32 for v3)
        then  u32      toc_count
        then  u8       signature_len
        then  char[]   signature

    toc entry (32 bytes, little endian):
        0x00 u64  path_hash
        0x08 u32  offset
        0x0C u32  compressed_size
        0x10 u32  decompressed_size
        0x14 u8   type      (0 = raw, 1 = zstd-compressed)
        0x15 u8   subchunk_count
        0x16 u16  first_subchunk
        0x18 u32  (reserved / checksum)

    subchunk table (u32 offset + u32 size, repeated), indexed from
    first_subchunk; used when subchunk_count > 0.

    Path names are NOT stored in the container -- only hashes. So the parser
    can enumerate and decompress every entry, but cannot tell you which
    champion a given entry belongs to from the archive alone.

CONSEQUENCE FOR OUR TASK
    We can decompress everything and then look for the JSON that contains
    champion/skin/chroma records by *content*, not by path. That is exactly
    what this tool does: decompress all entries up to a size budget, keep the
    ones that parse as JSON with the keys we need, and write a summary.

USAGE
    python tools/datamine/wad_extract.py --wad <file> [--max-mb 400]
        [--grep champions] [--out artifacts/skins_raw.json]
"""

import io
import json
import os
import struct
import sys

try:
    from compression import zstd  # Python 3.14+
except ImportError:
    zstd = None


def safeprint(*args, **kw):
    """Console here is GBK; drop characters it cannot encode instead of dying."""
    out = []
    for a in args:
        s = str(a)
        out.append("".join(ch if _enc_ok(ch) else "?" for ch in s))
    print(*out, **kw)


def _enc_ok(ch):
    try:
        ch.encode("gbk")
        return True
    except UnicodeEncodeError:
        return False


def parse_header(data):
    if data[:2] != b"RW":
        raise ValueError(f"not a WAD (magic {data[:2]!r})")
    major, minor = data[2], data[3]
    pos = 4
    name_len = data[pos]; pos += 1
    name = data[pos:pos + name_len].decode("latin-1"); pos += name_len
    toc_offset, entry_size, toc_count = struct.unpack_from("<III", data, pos)
    pos += 12
    sig_len = data[pos]; pos += 1
    signature = data[pos:pos + sig_len].decode("latin-1", "replace")
    return {
        "major": major, "minor": minor, "name": name,
        "toc_offset": toc_offset, "entry_size": entry_size,
        "toc_count": toc_count, "signature": signature,
    }


def iter_entries(data, hdr):
    toc = hdr["toc_offset"]
    n = hdr["toc_count"]
    esz = hdr["entry_size"]
    for i in range(n):
        base = toc + i * esz
        if base + 32 > len(data):
            break
        path_hash, offset, csize, dsize = struct.unpack_from("<QIII", data, base)
        ftype = data[base + 0x14]
        subcount = data[base + 0x15]
        first_sub = struct.unpack_from("<H", data, base + 0x16)[0]
        yield {
            "hash": path_hash, "offset": offset, "csize": csize,
            "dsize": dsize, "type": ftype, "subcount": subcount,
            "first_sub": first_sub,
        }


def decompress_entry(data, e):
    raw = data[e["offset"]: e["offset"] + e["csize"]]
    if e["type"] == 0:
        return raw
    if zstd is None:
        return None
    try:
        return zstd.decompress(raw)
    except Exception:
        # Some entries carry chunked zstd frames; try streaming.
        try:
            dctx = zstd.ZstdDecompressor()
            return dctx.decompress(raw)
        except Exception:
            return None


def looks_like_skin_json(obj):
    if not isinstance(obj, dict):
        return False
    if "skins" in obj and ("id" in obj or "alias" in obj or "name" in obj):
        return True
    if "chromas" in obj and "id" in obj:
        return True
    return False


def main(argv):
    wad = out = None
    max_mb = 400
    grep = None
    for i, a in enumerate(argv):
        if a == "--wad" and i + 1 < len(argv):
            wad = argv[i + 1]
        elif a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]
        elif a == "--max-mb" and i + 1 < len(argv):
            max_mb = int(argv[i + 1])
        elif a == "--grep" and i + 1 < len(argv):
            grep = argv[i + 1].encode()

    if not wad or not os.path.exists(wad):
        safeprint(f"ERROR: --wad not found: {wad}")
        return 2
    if zstd is None:
        safeprint("ERROR: compression.zstd unavailable (need Python 3.14+)")
        return 2

    data = open(wad, "rb").read()
    hdr = parse_header(data)
    safeprint(f"wad      : {os.path.basename(wad)}")
    safeprint(f"version  : {hdr['major']}.{hdr['minor']}  name={hdr['name']!r}")
    safeprint(f"signature: {hdr['signature'][:40]}")
    safeprint(f"entries  : {hdr['toc_count']:,}")
    safeprint()

    budget = max_mb * 1024 * 1024
    spent = 0
    kept = []
    scanned = 0

    for e in iter_entries(data, hdr):
        scanned += 1
        dsize = e["dsize"]
        # Skip giant payloads (textures, meshes) -- we want JSON, which is small.
        if dsize == 0 or dsize > 3 * 1024 * 1024:
            continue
        if spent > budget:
            safeprint(f"budget of {max_mb} MB reached after {scanned:,} entries")
            break
        blob = decompress_entry(data, e)
        if blob is None:
            continue
        spent += len(blob)

        if grep and grep not in blob:
            continue

        head = blob[:1]
        if head not in (b"{", b"["):
            continue
        try:
            obj = json.loads(blob.decode("utf-8"))
        except Exception:
            continue

        if looks_like_skin_json(obj):
            kept.append(obj)
        elif isinstance(obj, list) and obj and looks_like_skin_json(obj[0]):
            kept.extend(obj)

    safeprint(f"scanned   : {scanned:,} entries")
    safeprint(f"decompressed: {spent / 1024 / 1024:.1f} MB")
    safeprint(f"skin records: {len(kept)}")

    champs = {}
    for obj in kept:
        if "skins" in obj and isinstance(obj.get("id"), int):
            cid = obj["id"]
            champs[cid] = {
                "id": cid,
                "name": obj.get("name"),
                "alias": obj.get("alias"),
                "skins": [
                    {
                        "skin_id": s.get("id"),
                        "name": s.get("name"),
                        "chromas": [
                            {"chroma_id": c.get("id"), "name": c.get("name")}
                            for c in s.get("chromas", []) if isinstance(c, dict)
                        ],
                    }
                    for s in obj.get("skins", []) if isinstance(s, dict)
                ],
            }

    total_skins = sum(len(c["skins"]) for c in champs.values())
    total_chromas = sum(len(s["chromas"]) for c in champs.values() for s in c["skins"])
    safeprint(f"champions : {len(champs)}")
    safeprint(f"skins     : {total_skins}")
    safeprint(f"chromas   : {total_chromas}")

    if champs:
        sample = list(champs.values())[:2]
        for c in sample:
            safeprint(f"\n  {c['name']} ({c['alias']}) id={c['id']}")
            for s in c["skins"][:4]:
                safeprint(f"    skin {s['skin_id']}: {s['name']}  chromas={len(s['chromas'])}")

    if out and champs:
        os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
        json.dump(
            {"champion_count": len(champs), "champions": list(champs.values())},
            open(out, "w", encoding="utf-8"), ensure_ascii=False, indent=1,
        )
        safeprint(f"\nWROTE {out}")

    return 0 if champs else 3


if __name__ == "__main__":
    sys.exit(main(sys.argv))