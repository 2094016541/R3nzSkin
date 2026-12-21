"""merge_lcu_into_skin_table.py -- rebuild SkinTable.gen.hpp with chromas.

TWO-STAGE DESIGN
    Stage 1 (always available): Data Dragon gives skins + localized names for
    all 173 champions, but no chroma names.
    Stage 2 (needs the client running): the LCU gives chromas for every skin.

    This tool takes the LCU dump produced by lcu_fetch_skins.py and rewrites
    SkinTable.gen.hpp so the table carries real chroma rows. gen_skin_table.py
    stays the source of truth for "skins without chromas" so the project still
    builds on a machine that has never run the client.

CHROMA IDS
    The game identifies a chroma by (skin_id, chroma_index) inside the
    CharacterDataStack gear field, not by the LCU chroma id. The LCU chroma
    array order matches the in-game index order, so we use the array position
    as chroma_index and keep the LCU id alongside for traceability.

USAGE
    python tools/datamine/merge_lcu_into_skin_table.py \
        --lcu artifacts/lcu_skins.json \
        [--out R3nzSkin/SkinTable.gen.hpp]
"""

import json
import os
import sys

REPO = r"C:\Users\wang\Desktop\R3nzSkin"

# LCU champion alias -> in-game model name (CharacterDataStack.base_skin.model).
# LCU alias is the Data Dragon id; one champion differs from the game's internal
# model name: Fiddlesticks -> FiddleSticks (see tools/datamine/gen_skin_table.py
# GAME_MODEL_NAME and tools/diagnostics/check_champion_names.py).
GAME_MODEL_NAME = {
    "Fiddlesticks": "FiddleSticks",
}


def cstr(s):
    return (s or "").replace("\\", "\\\\").replace('"', '\\"')


def main(argv):
    lcu = out = None
    for i, a in enumerate(argv):
        if a == "--lcu" and i + 1 < len(argv):
            lcu = argv[i + 1]
        elif a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]

    lcu = lcu or os.path.join(REPO, "artifacts", "lcu_skins.json")
    out = out or os.path.join(REPO, "R3nzSkin", "SkinTable.gen.hpp")

    if not os.path.exists(lcu):
        print(f"ERROR: LCU dump not found: {lcu}")
        print("       Run tools/datamine/lcu_fetch_skins.py with the client open.")
        return 2

    data = json.load(open(lcu, encoding="utf-8"))
    champs = data.get("champions", [])
    print(f"lcu source : {lcu}")
    print(f"champions  : {len(champs)}")

    rows = []
    skins_n = chromas_n = 0

    for c in champs:
        alias = c.get("alias") or ""
        cname = c.get("name") or ""
        if not alias:
            continue
        alias = GAME_MODEL_NAME.get(alias, alias)
        for s in c.get("skins", []):
            sid = s.get("skin_id")
            if not isinstance(sid, int):
                continue
            sname = s.get("name") or ""
            rows.append((alias, cname, sid, sname, -1, ""))
            skins_n += 1
            for ci, ch in enumerate(s.get("chromas", []) or []):
                if not isinstance(ch, dict):
                    continue
                rows.append((alias, cname, sid, sname, ci, ch.get("name") or ""))
                chromas_n += 1

    print(f"skins      : {skins_n}")
    print(f"chromas    : {chromas_n}")

    if chromas_n == 0:
        print("\nERROR: the LCU dump contains no chromas -- refusing to overwrite")
        print("       the existing table with a strictly worse one.")
        return 3

    lines = []
    lines.append("// AUTO-GENERATED -- do not edit.")
    lines.append("// Source: League Client LCU (skins.json + champion-summary.json)")
    lines.append(f"// Merged: tools/datamine/merge_lcu_into_skin_table.py")
    lines.append(f"// Rows: {len(rows)}  (skins {skins_n}, chromas {chromas_n})")
    lines.append("//")
    lines.append("// Layout: one row per skin (chroma_index = -1) plus one row per")
    lines.append("// chroma (chroma_index = position in the client's chroma array,")
    lines.append("// which is the index the game's gear field expects).")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("namespace skin_table {")
    lines.append("")
    lines.append("struct SkinEntry {")
    lines.append("\tconst char* champion_key;")
    lines.append("\tconst char* champion_name;")
    lines.append("\tstd::int32_t skin_id;")
    lines.append("\tconst char* skin_name;")
    lines.append("\tstd::int32_t chroma_index;")
    lines.append("\tconst char* chroma_name;")
    lines.append("};")
    lines.append("")
    lines.append(f"inline constexpr int kSkinEntryCount = {len(rows)};")
    lines.append("")
    lines.append("inline constexpr SkinEntry kSkinTable[] = {")
    for alias, cname, sid, sname, ci, chname in rows:
        lines.append(
            f'\t{{ "{cstr(alias)}", "{cstr(cname)}", {sid}, '
            f'"{cstr(sname)}", {ci}, "{cstr(chname)}" }},'
        )
    lines.append("};")
    lines.append("")
    lines.append("} // namespace skin_table")
    lines.append("")

    text = "\n".join(lines)
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    open(out, "w", encoding="utf-8", newline="\n").write(text)
    print(f"\nWROTE {out}  ({len(text)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
