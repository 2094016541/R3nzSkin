#!/usr/bin/env python3
"""check_champion_names.py -- every SkinTable champion_key must equal the game's
real model name (CharacterDataStack.base_skin.model).

Why this exists
---------------
The runtime keys everything by the model string read out of the game object:
  - `change_skin` / GUI / hotkeys / reapply: `champions_skins[fnv::hash_runtime(model)]`
  - `stack_probe.cpp` `is_champion_model()`: validates the AString against the
    table's `model_name` set before locating CharacterDataStack.

If a table key differs from the in-game model name even by case, that champion
breaks in two places at once:
  1. skin list is empty -> GUI shows nothing and change_skin is never sent;
  2. the stack probe rejects the real model string -> probe fails ->
     CharacterDataStack offset stays unusable -> every write is skipped.

Ground truth: the game's per-champion asset WADs are named after the internal
model name: Game/DATA/FINAL/Champions/<ModelName>.wad.client
(e.g. FiddleSticks.wad.client). Data Dragon ids are identical for 172/173
champions; the only mismatch found was Data Dragon "Fiddlesticks" vs game
"FiddleSticks" (issue: 稻草人无法换肤, v1.3.4).

Usage:
  python tools/diagnostics/check_champion_names.py [--game-dir <Game dir>]
                                                    [--table <SkinTable.gen.hpp>]
Exit code 0 = all match, 1 = mismatch / unreadable.
"""

import argparse
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
DEFAULT_TABLE = os.path.join(ROOT, "R3nzSkin", "SkinTable.gen.hpp")

# Filenames that are not playable champions (game-mode helper assets).
IGNORE_GAME_WADS = {"TFTChampion"}

DEFAULT_GAME_DIRS = [
    r"D:\Game\weGameApps\英雄联盟\Game",
    r"C:\Program Files\League of Legends\Game",
]


def parse_table(path):
    text = open(path, encoding="utf-8").read()
    keys = re.findall(r'\{\s*"([^"]+)",\s*"[^"]*",\s*\d+\s*,', text)
    return set(keys), len(keys)


def scan_game_wads(game_dir):
    d = os.path.join(game_dir, "DATA", "FINAL", "Champions")
    if not os.path.isdir(d):
        raise FileNotFoundError(d)
    names = set()
    for f in os.listdir(d):
        m = re.match(r"^(.+)\.wad\.client$", f)
        if not m:
            continue
        n = m.group(1)
        if n.endswith(".zh_CN") or n.endswith(".en_US"):
            continue
        if n in IGNORE_GAME_WADS:
            continue
        names.add(n)
    return names


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", default=None)
    ap.add_argument("--table", default=DEFAULT_TABLE)
    args = ap.parse_args(argv)

    if not os.path.isfile(args.table):
        print("FAIL: table not found:", args.table)
        return 1

    keys, nrows = parse_table(args.table)
    print("table       :", args.table)
    print("rows        :", nrows, " distinct champion_keys:", len(keys))

    game_dir = args.game_dir
    if not game_dir:
        for c in DEFAULT_GAME_DIRS:
            if os.path.isdir(os.path.join(c, "DATA", "FINAL", "Champions")):
                game_dir = c
                break
    if not game_dir:
        print("SKIP: game dir not found (pass --game-dir to verify against WAD names)")
        return 0

    game = scan_game_wads(game_dir)
    print("game dir    :", game_dir)
    print("game wads   :", len(game))

    mismatch_case = []
    missing_in_table = []
    extra_in_table = []
    gl = {g.lower(): g for g in game}
    kl = {k.lower(): k for k in keys}
    for g in sorted(game):
        if g in keys:
            continue
        if g.lower() in kl:
            mismatch_case.append((g, kl[g.lower()]))
        else:
            missing_in_table.append(g)
    for k in sorted(keys):
        if k not in game and k.lower() not in gl:
            extra_in_table.append(k)

    ok = True
    if mismatch_case:
        ok = False
        print("\n[FAIL] case mismatch (game model name vs table champion_key):")
        for g, k in mismatch_case:
            print("   game=%-24s table=%s" % (g, k))
    if missing_in_table:
        ok = False
        print("\n[FAIL] in game but missing from table:")
        for g in missing_in_table:
            print("   ", g)
    if extra_in_table:
        ok = False
        print("\n[FAIL] in table but not a game WAD name:")
        for k in extra_in_table:
            print("   ", k)

    if ok:
        print("\nOK: all %d table champion_keys match the game's model names" % len(keys))
        return 0
    print("\nRESULT: FAIL")
    return 1


if __name__ == "__main__":
    sys.exit(main())
