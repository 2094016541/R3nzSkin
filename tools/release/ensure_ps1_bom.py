"""Give a .ps1 the UTF-8 BOM that Windows PowerShell 5.1 needs for CJK text.

Why
---
Windows PowerShell 5.1 decodes a BOM-less .ps1 using the *system* codepage
(GBK on a zh-CN machine). A UTF-8 file written without a BOM is therefore read
as mojibake, and any CJK literal in it -- a filename, a path, a message --
becomes garbage that cannot be opened.

Observed here: stage_release.ps1 resolved
    artifacts\\README-使用方法.md
to
    artifacts\\README-娴ｈ法鏁ら弬瑙勭《.md
and the release build failed with "missing source".

PowerShell 7 assumes UTF-8 and does not need the BOM, but 5.1 is what ships
with Windows and what `powershell.exe` runs. The BOM is harmless to 7.

Usage:
    python tools/release/ensure_ps1_bom.py <file.ps1> [...] [--apply]
"""
import glob
import sys


def check(path: str, apply: bool) -> bool:
    with open(path, "rb") as f:
        data = f.read()

    has_bom = data.startswith(b"\xef\xbb\xbf")
    try:
        data.decode("utf-8")
        utf8_ok = True
    except UnicodeDecodeError:
        utf8_ok = False

    non_ascii = any(b > 127 for b in data)

    if not utf8_ok:
        print("[FAIL] %s: not valid UTF-8" % path)
        return False

    if not non_ascii:
        # Pure ASCII: a BOM is unnecessary and would show up as a stray
        # character in diff tools. Skip.
        print("[ OK ] %s (ASCII, BOM not required)" % path)
        return True

    if has_bom:
        print("[ OK ] %s (UTF-8 BOM present)" % path)
        return True

    print("[FAIL] %s: non-ASCII text without a UTF-8 BOM "
          "(Windows PowerShell 5.1 will read it as the OEM codepage)" % path)

    if not apply:
        print("       re-run with --apply to add the BOM")
        return False

    with open(path, "wb") as f:
        f.write(b"\xef\xbb\xbf" + data)
    print("[FIXED] %s: BOM added" % path)
    return True


def main() -> int:
    args = [a for a in sys.argv[1:] if a != "--apply"]
    apply = "--apply" in sys.argv[1:]
    if not args:
        print(__doc__)
        return 1

    # Expand globs in-process: PowerShell does not expand a wildcard that is
    # passed to a native executable, it hands the pattern through literally.
    paths = []
    for a in args:
        if any(ch in a for ch in "*?"):
            found = sorted(glob.glob(a))
            if not found:
                print("[FAIL] pattern matched nothing: %s" % a)
                return 1
            paths.extend(found)
        else:
            paths.append(a)

    ok = True
    for p in paths:
        ok = check(p, apply) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
