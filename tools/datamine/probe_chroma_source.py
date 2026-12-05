"""probe_chroma_source.py -- find a source that actually carries chroma names.

STATE OF PLAY
    - Data Dragon champion/<key>.json gives skins but `chromas` is only a bool.
    - Community Dragon skins.json times out (the file is enormous).
    - The client WADs are encrypted/compressed with a non-standard header.

    So this probes several candidate endpoints and reports, for each, whether it
    returns real chroma name lists and how big the payload is. No guessing: it
    prints what each source actually gives.

USAGE
    python tools/datamine/probe_chroma_source.py
"""

import json
import sys
import urllib.error
import urllib.request

UA = {"User-Agent": "R3nzSkin-chroma-probe/1.0"}


def fetch(url, timeout=45):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read()


def describe(obj, label):
    """Print whether this object contains real chroma name lists."""
    if isinstance(obj, dict):
        keys = list(obj.keys())[:4]
        print(f"  {label}: dict, {len(obj)} keys, sample={keys}")
        # dig for a skins array
        for k, v in list(obj.items())[:1]:
            if isinstance(v, dict) and "skins" in v:
                return describe_skins(v["skins"], label + "." + k)
    elif isinstance(obj, list):
        print(f"  {label}: list, {len(obj)} items")
        if obj and isinstance(obj[0], dict):
            return describe_skins(obj, label)
    return None


def describe_skins(skins, label):
    total_chroma_names = 0
    sample = None
    for s in skins:
        ch = s.get("chromas")
        if isinstance(ch, list):
            named = [c for c in ch if isinstance(c, dict) and c.get("name")]
            total_chroma_names += len(named)
            if named and sample is None:
                sample = (s.get("name"), [c.get("name") for c in named[:3]])
    print(f"  {label}: {len(skins)} skins, {total_chroma_names} named chromas")
    if sample:
        print(f"    sample: {sample[0]} -> {sample[1]}")
    return total_chroma_names


def main():
    candidates = [
        ("ddragon championFull 16.23.1 zh_CN",
         "https://ddragon.leagueoflegends.com/cdn/16.23.1/data/zh_CN/championFull.json"),
        ("ddragon championFull en_US",
         "https://ddragon.leagueoflegends.com/cdn/16.23.1/data/en_US/championFull.json"),
        ("cdragon latest skins.json (zh_cn)",
         "https://raw.communitydragon.org/latest/plugins/rcp-be-lol-game-data/global/zh_cn/v1/skins.json"),
        ("cdragon latest champions summary",
         "https://raw.communitydragon.org/latest/plugins/rcp-be-lol-game-data/global/default/v1/champion-summary.json"),
    ]

    for label, url in candidates:
        print(f"\n=== {label} ===")
        print(f"  url: {url}")
        try:
            raw = fetch(url)
        except Exception as exc:
            print(f"  FAIL: {type(exc).__name__}: {str(exc)[:100]}")
            continue
        print(f"  bytes: {len(raw):,}")
        try:
            obj = json.loads(raw.decode("utf-8"))
        except Exception as exc:
            print(f"  not JSON: {exc}")
            continue

        if "championFull" in url or "champion-full" in url:
            data = obj.get("data", {})
            total = 0
            for key, champ in list(data.items()):
                total += describe_skins(champ.get("skins", []), key) or 0
            print(f"  TOTAL named chromas across all champions: {total}")
        else:
            describe(obj, label)

    return 0


if __name__ == "__main__":
    sys.exit(main())
