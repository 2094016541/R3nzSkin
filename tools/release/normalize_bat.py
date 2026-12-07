"""Normalise a .bat to what cmd.exe actually requires: ASCII + CRLF.

Why this exists
---------------
`cmd.exe` parses batch files as raw bytes in the OEM codepage. Two things
break it, and both happened here:

  LF-only line endings
      cmd tolerates LF for simple lines but loses sync on labels, `if (`
      blocks and multi-line `^` continuations -- it ends up executing
      fragments of a line as separate commands. Symptoms look like the
      script "randomly" calling commands named 'lease:' or 'kage_release.bat'.

  Non-ASCII bytes inside quotes
      The quote pairing is computed on the byte stream. A UTF-8 CJK character
      can contain 0x5C or 0x22-looking bytes once reinterpreted as GBK, so a
      quoted string terminates early and the remainder is executed.

This project already lost time to the same class of bug on build.bat (see
docs/06). Rather than remembering, make it a checked operation.

Usage:
    python tools/release/normalize_bat.py <file.bat> [--apply]
    python tools/release/normalize_bat.py tools/release/*.bat --apply

Exit 0 = file is already correct or was fixed. Exit 1 = problems remain.
"""
import glob
import sys


def check(path: str, apply: bool) -> bool:
    with open(path, "rb") as f:
        data = f.read()

    problems = []

    crlf = data.count(b"\r\n")
    lf_total = data.count(b"\n")
    if lf_total != crlf:
        problems.append("LF-only lines present (%d LF, %d CRLF)" % (lf_total, crlf))

    bad = [b for b in data if b > 127]
    if bad:
        # Report the first offending line so it can be found quickly.
        for i, line in enumerate(data.split(b"\n"), 1):
            if any(b > 127 for b in line):
                problems.append(
                    "non-ASCII byte on line %d (first: 0x%02X)" % (i, [b for b in line if b > 127][0])
                )
                break

    if not problems:
        print("[ OK ] %s" % path)
        return True

    for p in problems:
        print("[FAIL] %s: %s" % (path, p))

    if not apply:
        print("       re-run with --apply to normalise")
        return False

    # Normalise: LF -> CRLF, and refuse to continue if non-ASCII exists --
    # we cannot guess what the intent was, so deleting the bytes silently
    # would be worse than failing.
    if bad:
        print("       cannot auto-fix: non-ASCII content must be removed by hand")
        return False

    fixed = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
    # Strip a UTF-8 BOM if present.
    if fixed.startswith(b"\xef\xbb\xbf"):
        fixed = fixed[3:]
    with open(path, "wb") as f:
        f.write(fixed)
    print("[FIXED] %s: normalised to ASCII + CRLF" % path)
    return True


def main() -> int:
    args = [a for a in sys.argv[1:] if a != "--apply"]
    apply = "--apply" in sys.argv[1:]

    if not args:
        print(__doc__)
        return 1

    paths = []
    for a in args:
        paths.extend(glob.glob(a))

    ok = True
    for p in paths:
        ok = check(p, apply) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
