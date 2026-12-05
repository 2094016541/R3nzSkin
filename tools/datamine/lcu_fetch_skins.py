"""lcu_fetch_skins.py -- pull the full skin + chroma table from the running
League Client's local API (path A from docs/18).

WHY THE LCU
    The client renders champion/skin/chroma names in its own Collections page,
    so the data it serves to itself is authoritative and complete -- including
    chroma names, which neither Data Dragon (boolean only) nor the packaged
    WADs (non-standard container) gave us.

HOW IT AUTHENTICATES
    The client writes <root>\\LeagueClient\\lockfile as five colon-separated
    fields:

        <name>:<pid>:<port>:<password>:<protocol>

    Two auth schemes exist across builds:
      · Basic  base64("riot:" + password)          (older / most builds)
      · Bearer password                            (some newer builds)
    This tool tries Basic first, then Bearer, and reports which one worked.

TLS
    The endpoint is HTTPS with a self-signed certificate generated per install,
    so verification must be disabled. That is safe here because the request goes
    to 127.0.0.1 on a port the client itself published in the lockfile.

OUTPUT
    A JSON file shaped like the one gen_skin_table.py already understands,
    plus the raw LCU payload for reference:
        { "champions": [ { id, name, alias, skins: [
              { skin_id, name, is_base, chromas: [ {chroma_id, name} ] } ] } ] }

USAGE
    python tools/datamine/lcu_fetch_skins.py
        [--root "D:\\Game\\weGameApps\\英雄联盟"]
        [--out artifacts/lcu_skins.json]
        [--wait 300]
"""

import base64
import json
import os
import ssl
import sys
import time
import urllib.error
import urllib.request

DEFAULT_ROOT = r"D:\Game\weGameApps\英雄联盟"


def find_lockfile(root):
    for rel in (r"LeagueClient\lockfile", r"lockfile"):
        p = os.path.join(root, rel)
        if os.path.exists(p):
            return p
    return None


def read_lock(path):
    """Return dict(port, password, protocol) or None when the file is not ready."""
    try:
        with open(path, "r", encoding="utf-8") as fh:
            raw = fh.read().strip()
    except OSError:
        return None
    if not raw:
        return None
    parts = raw.split(":")
    if len(parts) < 5:
        return None
    name, pid, port, password, protocol = parts[0], parts[1], parts[2], parts[3], parts[4]
    try:
        port_i = int(port)
    except ValueError:
        return None
    return {"name": name, "pid": pid, "port": port_i,
            "password": password, "protocol": protocol}


def build_ssl_ctx():
    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    return ctx


def try_get(url, headers, ctx, timeout=30):
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=timeout, context=ctx) as r:
        return r.status, r.read()


def fetch_json(base, path, password, ctx):
    """Try Basic then Bearer; return (obj, scheme_used)."""
    url = f"{base}{path}"
    basic = base64.b64encode(f"riot:{password}".encode()).decode()
    schemes = [
        ("Basic", {"Authorization": f"Basic {basic}",
                   "Accept": "application/json"}),
        ("Bearer", {"Authorization": f"Bearer {password}",
                    "Accept": "application/json"}),
    ]
    last = None
    for name, hdrs in schemes:
        try:
            status, body = try_get(url, hdrs, ctx)
            if status == 200 and body:
                return json.loads(body.decode("utf-8")), name
            last = f"{name}: HTTP {status}"
        except urllib.error.HTTPError as e:
            last = f"{name}: HTTP {e.code}"
        except Exception as e:
            last = f"{name}: {type(e).__name__}: {str(e)[:80]}"
    raise RuntimeError(f"all auth schemes failed for {path} (last: {last})")


def sp(*a, **k):
    def ok(ch):
        try:
            ch.encode("gbk"); return True
        except UnicodeEncodeError:
            return False
    print(*["".join(c if ok(c) else "?" for c in str(x)) for x in a], **k)


def main(argv):
    root = out = None
    wait_s = 300
    for i, a in enumerate(argv):
        if a == "--root" and i + 1 < len(argv):
            root = argv[i + 1]
        elif a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]
        elif a == "--wait" and i + 1 < len(argv):
            wait_s = int(argv[i + 1])

    root = root or DEFAULT_ROOT
    out = out or os.path.join(os.path.dirname(os.path.dirname(
        os.path.dirname(os.path.abspath(__file__)))), "artifacts", "lcu_skins.json")

    sp(f"game root : {root}")
    lock = find_lockfile(root)
    if not lock:
        sp("ERROR: lockfile not found -- is the League Client installed here?")
        return 2
    sp(f"lockfile  : {lock}")

    # The client truncates/rewrites the lockfile while starting, so an empty
    # file just means "not ready yet". Wait for it instead of failing.
    info = None
    deadline = time.time() + wait_s
    announced = False
    while time.time() < deadline:
        info = read_lock(lock)
        if info:
            break
        if not announced:
            sp(f"waiting up to {wait_s}s for the client to publish its lockfile")
            announced = True
        time.sleep(2)

    if not info:
        sp(f"ERROR: lockfile still empty after {wait_s}s.")
        sp("       Start the League Client (not the in-game client) and retry.")
        return 3

    sp(f"port      : {info['port']}   protocol: {info['protocol']}")
    base = f"{info['protocol']}://127.0.0.1:{info['port']}"
    ctx = build_ssl_ctx()

    # --- 1) skins.json (skins + chromas) ---------------------------------
    sp("\nGET /lol-game-data/assets/v1/skins.json")
    try:
        skins_raw, scheme = fetch_json(base, "/lol-game-data/assets/v1/skins.json",
                                      info["password"], ctx)
    except Exception as exc:
        sp(f"  FAIL: {exc}")
        return 4
    sp(f"  auth scheme: {scheme}")
    sp(f"  entries    : {len(skins_raw) if hasattr(skins_raw, '__len__') else '?'}")

    # --- 2) champion summary (id -> name/alias) --------------------------
    sp("\nGET /lol-game-data/assets/v1/champion-summary.json")
    try:
        champs_raw, _ = fetch_json(base,
            "/lol-game-data/assets/v1/champion-summary.json", info["password"], ctx)
        sp(f"  champions  : {len(champs_raw)}")
    except Exception as exc:
        sp(f"  FAIL: {exc}")
        champs_raw = []

    champ_by_id = {}
    for c in champs_raw:
        cid = c.get("id")
        if isinstance(cid, int) and cid > 0:
            champ_by_id[cid] = {"name": c.get("name"), "alias": c.get("alias")}
    sp(f"  named ids  : {len(champ_by_id)}")

    # --- 3) join ---------------------------------------------------------
    # skins.json is keyed by skin id; each record carries championId,
    # isBase, name, and a chromas array with id+name.
    per_champ = {}
    total_chromas = 0
    for key, skin in skins_raw.items():
        if not isinstance(skin, dict):
            continue
        cid = skin.get("championId")
        if not isinstance(cid, int) or cid <= 0:
            continue
        chromas = []
        for ch in skin.get("chromas", []) or []:
            if isinstance(ch, dict):
                chromas.append({
                    "chroma_id": ch.get("id"),
                    "name": ch.get("name"),
                })
        total_chromas += len(chromas)

        entry = per_champ.setdefault(cid, {
            "id": cid,
            "name": champ_by_id.get(cid, {}).get("name"),
            "alias": champ_by_id.get(cid, {}).get("alias"),
            "skins": [],
        })
        entry["skins"].append({
            "skin_id": skin.get("id"),
            "name": skin.get("name"),
            "is_base": bool(skin.get("isBase")),
            "chromas": chromas,
        })

    total_skins = sum(len(v["skins"]) for v in per_champ.values())
    sp(f"\nchampions with skins : {len(per_champ)}")
    sp(f"skins                : {total_skins}")
    sp(f"chromas              : {total_chromas}")

    if total_chromas:
        sp("\nsample chromas:")
        shown = 0
        for v in per_champ.values():
            for s in v["skins"]:
                for c in s["chromas"]:
                    if c["name"]:
                        sp(f"  {v['name']} / {s['name']} / {c['name']}")
                        shown += 1
                        if shown >= 12:
                            break
                if shown >= 12:
                    break
            if shown >= 12:
                break

    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    json.dump(
        {"source": "lcu", "champion_count": len(per_champ),
         "skin_count": total_skins, "chroma_count": total_chromas,
         "champions": list(per_champ.values())},
        open(out, "w", encoding="utf-8"), ensure_ascii=False, indent=1,
    )
    sp(f"\nWROTE {out}")
    return 0 if per_champ else 5


if __name__ == "__main__":
    sys.exit(main(sys.argv))
