"""One-shot: retarget comments that still name files deleted in this cleanup.

Why this exists
---------------
`R3nzSkin.cpp` and `Hooks.cpp` carry long rationale comments that explain why
`hook_entry.cpp` is not compiled in proxy mode, and where the ImGui theme colours
came from (`tools/injector/injector_gui.cpp`). Both of those files were removed
as part of dropping the dead injection architecture.

The rationale is still worth keeping -- it explains why there is a local
`R3nzSkinSignalReady()` instead of the one hook_entry.cpp used to provide, and it
records the palette origin. But a comment that points at a file no longer in the
tree is worse than no comment: the next maintainer follows the reference and
finds nothing.

So: keep the reasoning, mark the referenced file as removed.

ASCII/UTF-8 handling: files are UTF-8 with CRLF. Everything is done on bytes so
the line endings and any non-ASCII comment text are preserved exactly.

Usage:
    C:\\Python314\\python.exe tools\\diagnostics\\retarget_removed_refs.py [--apply]
"""
import sys

# (path, needle, replacement, expected_count)
EDITS = [
    (
        "R3nzSkin/R3nzSkin.cpp",
        "由 hook_entry.cpp 提供（C 链接）".encode("utf-8"),
        "原由 hook_entry.cpp 提供（C 链接）；该文件已于 2026-12-07 随注入架构一起删除".encode("utf-8"),
        1,
    ),
    (
        "R3nzSkin/R3nzSkin.cpp",
        "代理模式下不编译 hook_entry.cpp —— 那条路径靠".encode("utf-8"),
        "代理模式下不再编译 hook_entry.cpp（已删除）——那条路径靠".encode("utf-8"),
        1,
    ),
    (
        "R3nzSkin/R3nzSkin.cpp",
        "事件名与 hook_entry.cpp 保持一致。".encode("utf-8"),
        "事件名沿用 hook_entry.cpp 当年的命名（该文件已删除）。".encode("utf-8"),
        1,
    ),
    (
        "R3nzSkin/R3nzSkin.cpp",
        "// 供 hook_entry.cpp 调用：由 SetWindowsHookEx 回调首次触发时起工作线程。".encode("utf-8"),
        "// 供 SetWindowsHookEx 路径调用：由回调首次触发时起工作线程。".encode("utf-8"),
        1,
    ),
    (
        "R3nzSkin/Hooks.cpp",
        "（数值取自 tools/injector/injector_gui.cpp 的 theme 命名空间）".encode("utf-8"),
        "（数值原取自 tools/injector/injector_gui.cpp 的 theme 命名空间；"
        "该文件已于 2026-12-07 随注入架构一起删除，此处数值即唯一来源）".encode("utf-8"),
        1,
    ),
]


def main() -> int:
    apply = "--apply" in sys.argv
    problems = 0

    for path, needle, repl, expected in EDITS:
        with open(path, "rb") as f:
            data = f.read()
        found = data.count(needle)
        if found != expected:
            print(f"[SKIP] {path}: expected {expected} occurrence(s), found {found}")
            print(f"       needle: {needle.decode('utf-8')[:60]}...")
            problems += 1
            continue
        if apply:
            with open(path, "wb") as f:
                f.write(data.replace(needle, repl))
            print(f"[ OK ] {path}: replaced 1 occurrence")
        else:
            print(f"[DRY ] {path}: would replace 1 occurrence")

    if problems:
        print(f"\n{problems} edit(s) could not be applied; inspect manually.")
        return 1
    if not apply:
        print("\nDry run only. Re-run with --apply to write.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
