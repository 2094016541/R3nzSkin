"""Update the doc-linkage table in docs/11 to match the 2026-12-07 structure.

docs/11 declares which document must be updated for each kind of change. Its
table still routes "build flow" to docs/03 (which describes the deleted
injector build) and has no row for the proxy build, the maintenance manual, or
the cleanup log. Following it as written sends the next maintainer to a
superseded document.

This replaces only the two mapping tables (1.2 and the change-type table), and
appends a note about the banner convention. The rule itself is untouched.

Encoding: the file is UTF-8. Newline style is detected and matched.
"""
import sys

PATH = "docs/11-变更与文档联动规范.md"

OLD_MAP_HEAD = "| 变更涉及 | 必须同步更新的文档 |"
OLD_MAP_END = "| 会话交接 | `HANDOFF.md` |"

NEW_MAP = """| 变更涉及 | 必须同步更新的文档 |
|---|---|
| **构建入口 / 产物名 / 参数** | `docs/26-维护手册-构建部署验证与二次开发.md` 第三节；`README.md` 构建节 |
| **部署步骤 / 哈希核对** | `docs/26` 第四节；`README.md` 部署节 |
| **验证步骤 / 判据行** | `docs/26` 第五、六节；`tools/diagnostics/report_logs.ps1` 的判据行 |
| **日志位置 / 格式** | `docs/26` 第六节；`docs/04-观测与日志.md`（历史） |
| **模块职责 / 调用链 / 扩展点** | `docs/26` 第七节 |
| **偏移 / 探针 / 兜底机制** | `docs/26` 第七节；对应轮次的 `docs/2x-*.md` |
| **删除或重构文件** | `docs/27-清理记录-删除注入架构与文档重整.md`；受影响的旧文档加历史横幅 |
| **代理 DLL 方案本身** | `docs/10-代理DLL动态换肤方案.md` |
| **国服适配策略** | `docs/07-国服适配方案.md` |
| **特征码表 / 取证** | `docs/17-参考工具逆向-国服特征码表.md` |
| **游戏内操作 / 菜单 / 键位** | `docs/26` 第五节；`README.md` 使用节；`docs/09`（历史） |
| **架构决策** | `docs/02-架构与设计决策.md` |
| **项目总述 / 交付状态** | `README.md`；`docs/README.md` 第三节「一句话现状」 |

> **已失效的路由**（2026-12-07 前使用，勿再参照）：
> 构建流程 → `docs/03-构建与验证.md`（描述已删除的注入器构建）、
> 注入/加载机制 → `docs/06-注入链路排查实录.md`（注入架构已删）、
> 会话交接 → `HANDOFF.md`（已被 `docs/26` 取代）。
> 这三处仅作历史参考，正文顶部已加历史横幅。"""


def main() -> int:
    apply = "--apply" in sys.argv
    with open(PATH, "rb") as f:
        data = f.read()

    crlf = data.count(b"\r\n")
    lf_only = data.count(b"\n") - crlf
    nl_seq = b"\r\n" if crlf > lf_only else b"\n"
    style = "CRLF" if nl_seq == b"\r\n" else "LF"

    text = data.decode("utf-8")
    newline = "\r\n" if nl_seq == b"\r\n" else "\n"

    start = text.find(OLD_MAP_HEAD)
    if start < 0:
        print("[FAIL] mapping-table header not found")
        return 1
    end = text.find(OLD_MAP_END, start)
    if end < 0:
        print("[FAIL] mapping-table last row not found")
        return 1
    end += len(OLD_MAP_END)

    old_block = text[start:end]
    new_block = NEW_MAP.replace("\n", newline)
    out = text[:start] + new_block + text[end:]

    print("style=%s  replaced %d bytes with %d bytes" % (style, len(old_block), len(new_block)))

    if apply:
        with open(PATH, "wb") as f:
            f.write(out.encode("utf-8"))
        print("[ OK ] wrote %s" % PATH)
    else:
        print("[DRY ] re-run with --apply to write")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
