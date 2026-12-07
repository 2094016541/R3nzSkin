"""Insert a "historical document" banner at the top of superseded docs.

Why
---
docs/01, 03 and 09 were written when the project shipped via an injector
(R3nzSkin.dll + R3nzSkin_Injector.exe). That architecture was deleted on
2026-12-07, but those three files still describe it -- 76 mentions between them.

Rewriting them would destroy the historical record, which is the whole point of
keeping docs/01..25. Instead each gets a short banner that says: still valid as
history, not valid as instructions, current entry point is doc 26.

The banner is inserted immediately after the H1 title line, before the existing
blockquote, so the first thing a reader sees is the warning.

Encoding: files are UTF-8 with CRLF. All edits are byte-level and the banner
itself is written with CRLF endings to match.

Usage:
    C:\\Python314\\python.exe tools\\diagnostics\\add_historical_banner.py [--apply]
"""
import sys

BANNER_LINES = [
    "",
    "> ## ⚠️ 历史文档（2026-12-07 标注）",
    ">",
    "> 本文写于**注入器架构**时期（`R3nzSkin.dll` + `R3nzSkin_Injector.exe`）。",
    "> 那套架构已于 2026-12-07 **整体删除**，本文中关于注入器、`build.bat`、",
    "> `.vcxproj`、`.sln` 的操作说明**均已失效，不要照做**。",
    ">",
    "> **当前构建/部署/验证请看 `docs/26-维护手册-构建部署验证与二次开发.md`。**",
    ">",
    "> 保留本文是因为它记录了当时的实测证据与分析过程，可用于核对结论来源。",
    "> 删除原因见 `docs/27-清理记录-删除注入架构与文档重整.md`。",
    "",
]

TARGETS = [
    "docs/01-项目概述与交付.md",
    "docs/03-构建与验证.md",
    "docs/09-游戏内使用与操作.md",
    "docs/02-架构与设计决策.md",
    "docs/10-代理DLL动态换肤方案.md",
]

MARKER = "历史文档（2026-12-07 标注）"


def main() -> int:
    apply = "--apply" in sys.argv
    rc = 0

    for path in TARGETS:
        with open(path, "rb") as f:
            data = f.read()

        if MARKER.encode("utf-8") in data:
            print("[SKIP] %s: banner already present" % path)
            continue

        # Detect the file's actual newline style and match it. docs/ is a mix:
        # the 01..09 series uses LF, later files use CRLF. Forcing one style
        # would rewrite every line of the file, which shows up as a whole-file
        # diff and destroys the ability to see what actually changed.
        crlf = data.count(b"\r\n")
        lf_only = data.count(b"\n") - crlf
        nl_seq = b"\r\n" if crlf > lf_only else b"\n"

        banner = nl_seq.join(line.encode("utf-8") for line in BANNER_LINES)

        # Insert after the first line (the H1 title).
        nl = data.find(nl_seq)
        if nl < 0:
            print("[FAIL] %s: no newline found at all" % path)
            rc = 1
            continue

        head = data[: nl + len(nl_seq)]
        tail = data[nl + len(nl_seq) :]
        out = head + banner + tail

        style = "CRLF" if nl_seq == b"\r\n" else "LF"
        if apply:
            with open(path, "wb") as f:
                f.write(out)
            print("[ OK ] %s: banner inserted, %s style (%d -> %d bytes)"
                  % (path, style, len(data), len(out)))
        else:
            print("[DRY ] %s: would insert banner, %s style (%d -> %d bytes)"
                  % (path, style, len(data), len(out)))

    if not apply:
        print("\nDry run only. Re-run with --apply to write.")
    return rc

    if not apply:
        print("\nDry run only. Re-run with --apply to write.")
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
