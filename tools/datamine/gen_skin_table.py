"""gen_skin_table.py -- build a static skin + chroma table from Data Dragon.

DECISION RECORD (why Data Dragon, not the game's own memory)
    Three sources were evaluated for "give the user real skin names and their
    chromas":

      A. In-game string table via translateString
         SIG_TRANSLATESTR reports hits=0 on the CN client, so this path is dead
         until that signature is solved. It would also require a live process.

      B. The League Client's asset WADs (default-assets.wad)
         The container is "RW" v3.4 but its header is not laid out the way the
         public format docs describe (name/signature fields contain high-entropy
         bytes), and the entries are zstd frames this Python cannot frame-walk
         reliably. Reverse-engineering the exact variant is unbounded work for
         a table that is pure reference data.

      C. Riot's Data Dragon CDN
         Plain JSON, versioned, authoritative, and the CN build we target is
         16.23.843.7614 -- Data Dragon's current version is 16.23.1, an exact
         match. Skin and chroma entries carry both an id and a display name.

    C wins. The output is compiled INTO the DLL as a static table, so the game
    process needs no network access at runtime -- important because the game is
    behind ACE and outbound calls from inside it are a bad idea.

WHAT IS GENERATED
    R3nzSkin/SkinTable.gen.hpp containing:
        inline constexpr SkinEntry kSkinTable[] = { ... };
    where each entry is
        { champion_key, skin_id, "Skin Name", chroma_index, "Chroma Name" }
    One row per (skin) and one extra row per (skin, chroma), so the GUI can
    present "Ahri - 4 狐火" and, indented under it, each chroma. A skin with no
    chromas produces one row with chroma_index = -1.

USAGE
    python tools/datamine/gen_skin_table.py [--version 16.23.1]
        [--locale zh_CN] [--out R3nzSkin/SkinTable.gen.hpp]
"""

import json
import os
import sys
import urllib.request

REPO = r"C:\Users\wang\Desktop\R3nzSkin"
DDRAGON = "https://ddragon.leagueoflegends.com"
UA = "R3nzSkin-skin-table-generator/1.0"

# Data Dragon champion id -> in-game model name (CharacterDataStack.base_skin.model).
#
# Why this table exists: the runtime hashes the model string read from the game
# (get_model_str()) and looks it up in champions_skins; the stack probe also
# validates against this exact set. If a Data Dragon id differs from the game's
# internal model name even by case, that champion is silently unskinnable:
#   - map lookup misses -> empty skin list -> no change_skin
#   - stack_probe is_champion_model() rejects the real model string -> probe
#     fails -> CharacterDataStack offset unusable -> change_skin skipped
#
# Ground truth = Game/DATA/FINAL/Champions/<ModelName>.wad.client. Comparing
# all 174 WAD names against the 173 Data Dragon ids shows exactly ONE
# mismatch: Data Dragon "Fiddlesticks" vs game "FiddleSticks".
# Check with: python tools/diagnostics/check_champion_names.py
GAME_MODEL_NAME = {
    "Fiddlesticks": "FiddleSticks",
}


def http_json(url):
    req = urllib.request.Request(url, headers={"User-Agent": UA})
    with urllib.request.urlopen(req, timeout=60) as r:
        return json.loads(r.read().decode("utf-8"))


def latest_version():
    return http_json(f"{DDRAGON}/api/versions.json")[0]


def main(argv):
    version = locale = out = None
    for i, a in enumerate(argv):
        if a == "--version" and i + 1 < len(argv):
            version = argv[i + 1]
        elif a == "--locale" and i + 1 < len(argv):
            locale = argv[i + 1]
        elif a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]

    version = version or latest_version()
    locale = locale or "zh_CN"
    out = out or os.path.join(REPO, "R3nzSkin", "SkinTable.gen.hpp")

    print(f"version: {version}")
    print(f"locale : {locale}")

    index = http_json(f"{DDRAGON}/cdn/{version}/data/{locale}/champion.json")
    champs = index["data"]
    print(f"champions in index: {len(champs)}")

    rows = []
    per_champ_detail_fail = 0

    for key, c in sorted(champs.items(), key=lambda kv: kv[1]["key"]):
        # champion.json carries only a summary; full skin+chroma list is in
        # champion/<key>.json
        try:
            detail = http_json(
                f"{DDRAGON}/cdn/{version}/data/{locale}/champion/{key}.json"
            )["data"][key]
        except Exception as exc:
            per_champ_detail_fail += 1
            print(f"  WARN {key}: {exc}")
            continue

        champ_name = detail.get("name", key)
        # Emit the in-game model name, not the Data Dragon id (see GAME_MODEL_NAME).
        model_key = GAME_MODEL_NAME.get(key, key)
        for skin in detail.get("skins", []):
            sid = skin.get("num")
            sname = skin.get("name", "")
            if sid is None:
                continue
            # Data Dragon marks the default skin as num=0 with name == champion
            rows.append((model_key, champ_name, int(sid), sname, -1, ""))

            # `chromas` is not always a list: Data Dragon emits `true` for some
            # entries (meaning "has chromas, list not expanded") and omits it for
            # others. Guard the type instead of assuming a sequence.
            raw_chromas = skin.get("chromas")
            chroma_list = raw_chromas if isinstance(raw_chromas, list) else []

            for ci, chroma in enumerate(chroma_list):
                if not isinstance(chroma, dict):
                    continue
                cname = chroma.get("name") or ""
                rows.append((model_key, champ_name, int(sid), sname, ci, cname))

    print(f"detail fetch failures: {per_champ_detail_fail}")
    print(f"rows (skins + chromas): {len(rows)}")

    skins = sum(1 for r in rows if r[4] == -1)
    chromas = len(rows) - skins
    print(f"  skins  : {skins}")
    print(f"  chromas: {chromas}")

    # ---- emit C++ -------------------------------------------------------
    def cstr(s):
        # Escape for a C string literal; the file is written as UTF-8 and the
        # project compiles with /utf-8, so CJK passes through verbatim.
        return s.replace("\\", "\\\\").replace('"', '\\"')

    lines = []
    lines.append("// AUTO-GENERATED by tools/datamine/gen_skin_table.py -- do not edit.")
    lines.append(f"// Source: Data Dragon {version} / {locale}")
    lines.append(f"// Rows: {len(rows)}  (skins {skins}, chromas {chromas})")
    lines.append("//")
    lines.append("// Layout: one row per skin (chroma_index = -1) plus one row per")
    lines.append("// chroma of that skin (chroma_index >= 0). The GUI lists skins and")
    lines.append("// nests the chromas beneath the owning skin.")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("namespace skin_table {")
    lines.append("")
    lines.append("struct SkinEntry {")
    lines.append("\tconst char* champion_key;   // game model name (Data Dragon id, except Fiddlesticks -> FiddleSticks)")
    lines.append("\tconst char* champion_name;  // localized display name")
    lines.append("\tstd::int32_t skin_id;       // skin num used by change_skin")
    lines.append("\tconst char* skin_name;      // localized skin name")
    lines.append("\tstd::int32_t chroma_index;  // -1 = the skin itself, >=0 = a chroma")
    lines.append("\tconst char* chroma_name;    // empty when chroma_index < 0")
    lines.append("};")
    lines.append("")
    lines.append(f"inline constexpr int kSkinEntryCount = {len(rows)};")
    lines.append("")
    lines.append("inline constexpr SkinEntry kSkinTable[] = {")
    for key, cname, sid, sname, ci, chname in rows:
        lines.append(
            f'\t{{ "{cstr(key)}", "{cstr(cname)}", {sid}, '
            f'"{cstr(sname)}", {ci}, "{cstr(chname)}" }},'
        )
    lines.append("};")
    lines.append("")
    lines.append("} // namespace skin_table")
    lines.append("")

    text = "\n".join(lines)

    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    with open(out, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)

    print(f"\nWROTE {out}  ({len(text)} bytes)")

    # Show a sample so the operator can eyeball real names.
    print("\nsample rows:")
    for r in rows[:6]:
        print(f"  {r[1]} | skin {r[2]} | {r[3]} | chroma {r[4]} {r[5]}")

    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
