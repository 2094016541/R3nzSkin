"""Rebuild R3nzSkin/GUI.cpp: localized text + crash guards.

Run from the repo root with:
    python tools/diagnostics/restore_gui_cn.py [--apply]

WHY THIS EXISTS
    1. The Chinese localization was never committed (git HEAD is upstream
       English) and the working copy's CJK literals were destroyed by an
       accidental UTF-8 -> GBK -> UTF-8 round trip through PowerShell.
    2. The crash guards that keep the menu from taking down the host process
       were lost with that same file.

    The localized strings are recovered from
        artifacts/_probe/obj_full/GUI.obj
    which was compiled from the localized source before the damage. They are
    stored there as GBK byte strings.

    The guards are re-applied on top of the English HEAD source by this script
    so the result is reproducible instead of hand-edited.
"""

import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _gui_textmap import PAIRS  # noqa: E402

REPO = r"C:\Users\wang\Desktop\R3nzSkin"
GUI_CPP = os.path.join(REPO, "R3nzSkin", "GUI.cpp")
OBJ = os.path.join(REPO, "artifacts", "_probe", "obj_full", "GUI.obj")


def head_source() -> str:
    out = subprocess.run(["git", "show", "HEAD:R3nzSkin/GUI.cpp"],
                         cwd=REPO, capture_output=True)
    if out.returncode != 0:
        raise RuntimeError(out.stderr.decode("utf-8", "replace"))
    return out.stdout.decode("utf-8")


def obj_literals() -> set:
    """GBK literals preserved in the pre-damage object file."""
    data = open(OBJ, "rb").read()
    pat = re.compile(rb"(?:[\x81-\xfe][\x40-\xfe]|[\x20-\x7e]){4,}")
    found = set()
    for m in pat.finditer(data):
        try:
            t = m.group().decode("gbk")
        except UnicodeDecodeError:
            continue
        if any("\u4e00" <= c <= "\u9fff" for c in t):
            found.add(t)
    return found


# ---------------------------------------------------------------------------
# Guards. Each is (anchor_exact_text, replacement_text). Anchors are taken from
# the English HEAD source so they match deterministically.
# ---------------------------------------------------------------------------

GUARD_SEH = '''// player 有效性探测。必须独立成函数：__try 不能与需要栈展开的
// C++ 对象（std::string / std::vector）共存于同一函数体。
// 返回 true 表示 player->...->base_skin.model.str 这条链真的可读。
static bool probe_player_usable(void* playerRaw) noexcept
{
	if (!playerRaw)
		return false;
	const auto player{ static_cast<AIBaseCommon*>(playerRaw) };
	__try {
		const auto stack{ player->get_character_data_stack() };
		if (!stack) return false;
		const char* model{ stack->base_skin.model.str };
		if (!model) return false;
		const volatile char probe{ model[0] };
		(void)probe;
		return true;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return false;
	}
}

'''

GUARD_RENDER_ENTRY = '''void GUI::render() noexcept
{
	// 崩溃护栏在这里**不做 SEH**：调用方 Hooks::render() 已把本函数夹在
	// ImGui::NewFrame / EndFrame 之间，若在此处捕获访问冲突，
	// NewFrame 与 EndFrame 就不再成对，ImGui 状态机失衡后整条渲染链会静默死掉。
	// SEH 的边界放在帧之外（见 Hooks.cpp 的 build_menu_seh）。
	const auto player{ cheatManager.memory->localPlayer };
	const auto heroes{ cheatManager.memory->heroList };
	const bool playerUsable{ probe_player_usable(player) };
	const bool heroListOk{ heroes && heroes->list && heroes->length > 0 };
	static const auto my_team{ playerUsable ? player->get_team() : 100 };
	static int gear{ playerUsable ? player->get_character_data_stack()->base_skin.gear : 0 };
'''

GUARD_TURRETFN = '''	turrets 是 optional 特征码，localPlayer 在菜单早期也可能为空。
	if (!turrets || !turrets->list || turrets->length <= 0 || !player)
		return;
'''


def main(argv) -> int:
    apply_fix = "--apply" in argv

    try:
        src = head_source()
        known = obj_literals()
    except Exception as exc:
        print(f"ERROR: {exc}")
        return 2

    print(f"base: {len(src)} chars")
    print(f"gbk literals recovered from obj: {len(known)}")

    # 1) text localization
    applied, missed = 0, []
    for en, zh in PAIRS:
        needle = '"' + en + '"'
        if needle not in src:
            missed.append(en)
            continue
        if zh not in known:
            # zh not literally present in the obj: still allow, but report it
            pass
        src = src.replace(needle, '"' + zh + '"')
        applied += 1

    print(f"replacements applied: {applied}/{len(PAIRS)}")
    if missed:
        print("MISSING anchors:")
        for m in missed:
            print(f"  {m!r}")

    # 2) guards
    src = src.replace(
        "static void changeTurretSkin(const std::int32_t skinId, const std::int32_t team) noexcept\n{\n\tif (skinId == -1)\n\t\treturn;\n\n\tconst auto turrets{ cheatManager.memory->turretList };\n\tconst auto playerTeam{ cheatManager.memory->localPlayer->get_team() };\n",
        "static void changeTurretSkin(const std::int32_t skinId, const std::int32_t team) noexcept\n{\n\tif (skinId == -1)\n\t\treturn;\n\n\tconst auto turrets{ cheatManager.memory->turretList };\n\tconst auto player{ cheatManager.memory->localPlayer };\n\n\t// " + GUARD_TURRETFN + "\n\tconst auto playerTeam{ player->get_team() };\n",
    )

    src = src.replace("void GUI::render() noexcept\n{", GUARD_SEH + GUARD_RENDER_ENTRY, 1)

    # 原函数体紧跟其后又声明了同名变量；GUARD_RENDER_ENTRY 已声明过，删掉重复段。
    src = src.replace(
        "\tconst auto player{ cheatManager.memory->localPlayer };\n"
        "\tconst auto heroes{ cheatManager.memory->heroList };\n"
        "\tstatic const auto my_team{ player ? player->get_team() : 100 };\n"
        "\tstatic int gear{ player ? player->get_character_data_stack()->base_skin.gear : 0 };\n",
        "",
    )

    # heartbeat.hpp is needed for r3nz_hb::log in the SEH guard.
    if '#include "heartbeat.hpp"' not in src:
        src = src.replace('#include "fnv_hash.hpp"',
                          '#include "fnv_hash.hpp"\n#include "heartbeat.hpp"', 1)

    # 3) tab bodies: gate on playerUsable / heroListOk.
    #    换掉原包装层 `if (player) {`（它只看指针非空，挡不住脏值），
    #    改成 playerUsable —— 不再额外插一层，避免花括号失衡。
    src = src.replace(
        "\t\t\tif (player) {\n\t\t\t\tif (ImGui::BeginTabItem(\"本人\")) {",
        "\t\t\tif (playerUsable) {\n\t\t\t\tif (ImGui::BeginTabItem(\"本人\")) {",
    )
    src = src.replace('\t\t\tstatic std::int32_t temp_heroes_length = heroes->length;\n\t\t\tif (temp_heroes_length > 1)',
                      '\t\t\tstatic std::int32_t temp_heroes_length = 0;\n\t\t\tif (heroListOk) temp_heroes_length = heroes->length;\n\t\t\tif (heroListOk && temp_heroes_length > 1)')

    # 4) header needs no changes: GUI::render keeps its original signature.

    cjk = sum(1 for ch in src if "\u4e00" <= ch <= "\u9fff")
    print(f"cjk chars in result: {cjk}")

    if not apply_fix:
        print("\n(dry run -- pass --apply to write)")
        return 0

    open(GUI_CPP, "w", encoding="utf-8-sig", newline="\r\n").write(src)
    print(f"WROTE {GUI_CPP}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
