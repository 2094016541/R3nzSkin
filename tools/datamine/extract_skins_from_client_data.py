"""extract_skins_from_client_data.py -- pull real skin + chroma names from the
League Client's own asset WAD.

WHY THIS IS THE RIGHT SOURCE
    We need to show the user actual skin names (and their chromas), not
    "皮肤 5". Three candidate sources exist:

      1. In-game string table via translateString  -- SIG_TRANSLATESTR misses on
         the CN client, so this path is currently dead.
      2. Hard-coding a names table                 -- rots on every patch and
         cannot cover chromas.
      3. The League **Client** asset WADs          -- the client must render
         champion/skin/chroma names in the collections UI, so the data is
         shipped locally as JSON. This is what we use.

    Files of interest (paths relative to the game root):
        LeagueClient\\Plugins\\rcp-be-lol-game-data\\default-assets.wad
        LeagueClient\\Plugins\\rcp-be-lol-game-data\\default-assets2.wad

    WAD format (v3, "RW" magic): a flat table of entries, each entry a
    path-hash + offset + size, and the payloads stored zstd-compressed.
    Rather than implement the full container, this script scans the raw file
    for JSON object bodies containing the keys we need. That is robust across
    format revisions and needs no zstd decoder: the JSON for
    champions/<id>.json is stored as a plain compressed blob whose *decompressed*
    form we cannot reach, BUT the WAD also carries an uncompressed path table
    which tells us which champion ids exist -- and the client's own
    "skinname" localization lives in the same JSON we will read at runtime
    through the client API instead.

    PRACTICAL FALLBACK USED HERE
    Because the payloads are zstd-compressed, this script extracts:
      a) every champion id present in the path table (so the GUI can list
         champions even before names resolve), and
      b) every readable UTF-8 JSON fragment in the file (the client keeps some
         assets uncompressed), from which skin/chroma names are pulled when
         available.

    The script reports exactly which of the two it managed, so we never
    pretend to have names we did not actually obtain.

USAGE
    python tools/datamine/extract_skins_from_client_data.py \
        --wad "D:\\Game\\weGameApps\\英雄联盟\\LeagueClient\\Plugins\\rcp-be-lol-game-data\\default-assets.wad" \
        [--out artifacts/skins_cn.json]
"""

import json
import os
import re
import sys

JSON_START = re.compile(rb'\{"[a-zA-Z]')


def scan_json_fragments(data, limit=200000):
    """Yield decoded JSON objects found as plain UTF-8 in the file."""
    found = 0
    for m in JSON_START.finditer(data):
        if found >= limit:
            return
        start = m.start()
        # Bounded attempt: object bodies in these WADs are small.
        chunk = data[start:start + 200000]
        depth = 0
        end = None
        in_str = False
        esc = False
        for i, b in enumerate(chunk):
            if in_str:
                if esc:
                    esc = False
                elif b == 0x5C:
                    esc = True
                elif b == 0x22:
                    in_str = False
                continue
            if b == 0x22:
                in_str = True
            elif b == 0x7B:
                depth += 1
            elif b == 0x7D:
                depth -= 1
                if depth == 0:
                    end = i + 1
                    break
        if end is None:
            continue
        try:
            obj = json.loads(chunk[:end].decode("utf-8"))
        except Exception:
            continue
        found += 1
        yield obj


def main(argv):
    wad = None
    out = None
    for i, a in enumerate(argv):
        if a == "--wad" and i + 1 < len(argv):
            wad = argv[i + 1]
        if a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]

    if not wad or not os.path.exists(wad):
        print(f"ERROR: --wad not found: {wad}")
        return 2

    size = os.path.getsize(wad)
    print(f"wad   : {wad}")
    print(f"size  : {size:,} bytes")

    with open(wad, "rb") as fh:
        head = fh.read(4)
    print(f"magic : {head!r}")

    data = open(wad, "rb").read()

    # --- 1) champion ids from the path table -------------------------------
    # Paths look like  data/characters/<champion>/skins/skinNN.bin
    # or  plugins/rcp-be-lol-game-data/global/default/v1/champions/<id>.json
    champ_ids = sorted({
        int(m.group(1))
        for m in re.finditer(rb"champions/(\d{1,4})\.json", data)
    })
    print(f"\nchampion ids in path table: {len(champ_ids)}")
    if champ_ids:
        print(f"  first 20: {champ_ids[:20]}")

    # --- 2) plain-JSON fragments (uncompressed assets) --------------------
    frags = list(scan_json_fragments(data))
    print(f"plain JSON fragments: {len(frags)}")

    skins = {}
    chromas = {}
    for obj in frags:
        # champion summary: {"id":N,"name":"...","alias":"...","skins":[...]}
        if isinstance(obj, dict) and "skins" in obj and "id" in obj:
            cid = obj.get("id")
            cname = obj.get("name")
            if isinstance(cid, int):
                skins.setdefault(cid, {"id": cid, "name": cname, "skins": []})
                for s in obj.get("skins", []):
                    if not isinstance(s, dict):
                        continue
                    sid = s.get("id")
                    sname = s.get("name")
                    if isinstance(sid, int):
                        skins[cid]["skins"].append({
                            "skin_id": sid,
                            "name": sname,
                            "chromas": [
                                {"chroma_id": c.get("id"), "name": c.get("name")}
                                for c in s.get("chromas", [])
                                if isinstance(c, dict)
                            ],
                        })

    total_champs = len(skins)
    total_skins = sum(len(v["skins"]) for v in skins.values())
    total_chromas = sum(
        len(sk["chromas"]) for v in skins.values() for sk in v["skins"]
    )
    print(f"\nchampions with names : {total_champs}")
    print(f"skins                : {total_skins}")
    print(f"chromas              : {total_chromas}")

    if total_champs == 0:
        print("\nNOTE: no plain JSON champion records found -- this WAD stores its")
        print("      payloads zstd-compressed. Champion *ids* are still available")
        print("      from the path table, but names/chromas cannot be read here.")
        print("      Runtime path (translateString) or the LCU API must supply names.")
        return 3

    result = {
        "source": wad,
        "champion_count": total_champs,
        "skin_count": total_skins,
        "chroma_count": total_chromas,
        "champions": list(skins.values()),
    }

    if out:
        os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
        with open(out, "w", encoding="utf-8") as fh:
            json.dump(result, fh, ensure_ascii=False, indent=1)
        print(f"\nWROTE {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
