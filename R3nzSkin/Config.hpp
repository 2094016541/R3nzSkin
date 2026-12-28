#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

#include "config_paths.hpp"

#include "json/json.hpp"

#include "Utils.hpp"

using json = nlohmann::json;

class Config {
public:
	void init() noexcept;
	void save() noexcept;
	void load() noexcept;
	void reset() noexcept;

	KeyBind menuKey{ KeyBind(KeyBind::INSERT) };
	// 【2026-12-06 按用户要求校正方向】
	//
	// 用户要求：PageUp = 上一个皮肤，PageDown = 下一个皮肤。
	//
	// 此前默认值写反了（nextSkinKey = PAGE_UP），于是 PageUp 触发"下一个"，
	// 而 GUI 又把 nextSkinKey 标成「下一个皮肤按键」——显示与实际都是反的。
	// 现在 nextSkinKey 绑 PAGE_DOWN、previousSkinKey 绑 PAGE_UP，
	// GUI 标签语义（next=下一个 / previous=上一个）与按键方向一致。
	KeyBind nextSkinKey{ KeyBind(KeyBind::PAGE_DOWN) };
	KeyBind previousSkinKey{ KeyBind(KeyBind::PAGE_UP) };
	bool rainbowText{ false };
	float fontScale{ 1.0f };
	bool heroName{ true };
	// 【2026-12-06 按用户要求】快捷换肤默认开启。
	// 键位保持 PageUp = 上一个皮肤 / PageDown = 下一个皮肤。
	bool quickSkinChange{ true };
	// player
	std::int32_t current_combo_skin_index{ 0 };

	// 【2026-12-28 issue #4】按英雄读取上次保存的皮肤序号。
	// 0 = 默认皮肤；>0 = champions_skins 下标 + 1。
	// 供 Hooks::init() 在确认当前玩家模型名后调用（Config::load() 太早，
	// 那时 localPlayer / 模型名还不可读）。
	[[nodiscard]] std::int32_t saved_skin_index_for_model(const char* model) const noexcept;

	// 【2026-12-05】炫彩选择（0 = 无炫彩，>0 = chroma_names 的下标 + 1）。
	// 对应游戏里的 CharacterDataStack::base_skin.gear。
	std::int32_t current_combo_chroma_index{ 0 };

	// ===================================================================
	// 【2026-12-07 弃用】小兵 / 防御塔 / 野怪 / 饰品换肤已移除
	//
	// 真机实测这四类下发不生效，用户界面上的对应控件也已删除
	// （详见 docs/23、24、25 与 GUI.cpp 顶部说明）。
	//
	// 字段**继续保留**，原因有二：
	//   1. 旧配置文件里存着这些 key。删字段会让 Config::load() 的
	//      读取路径变化，可能触发一次不必要的配置迁移；
	//   2. 保留的成本只是几个 int 和一个 map，删掉的收益接近零。
	// 保留但不再有任何代码写入或读取它们的**功能语义** ——
	// 现在只剩 Config.cpp 的序列化/反序列化在搬运这些值。
	//
	// 若将来恢复这四类换肤，这些字段可以直接复用。
	// ===================================================================

	// minion（已弃用，仅保留配置兼容）
	std::int32_t current_combo_minion_index{ 0 };
	std::int32_t current_minion_skin_index{ -1 };

	// ward（已弃用，仅保留配置兼容）
	std::int32_t current_combo_ward_index{ 0 };
	std::int32_t current_ward_skin_index{ -1 };

	// turrets（已弃用，仅保留配置兼容）
	std::int32_t current_combo_order_turret_index{ 0 };
	std::int32_t current_combo_chaos_turret_index{ 0 };

	// other champions
	std::map<std::uint64_t, std::int32_t> current_combo_ally_skin_index;
	std::map<std::uint64_t, std::int32_t> current_combo_enemy_skin_index;

	// jungle mobs（已弃用，仅保留配置兼容）
	std::map<std::uint64_t, std::int32_t> current_combo_jungle_mob_skin_index;
private:
	std::filesystem::path path;

	// 上次**成功落盘**的 payload 字节。空 = 本进程还没有成功写过任何东西
	// （此时一律照常写，不做跳过判定）。
	// 只在"确实写成功了"之后更新：写失败/提交失败时不更新，否则下一次会被
	// 错误地判定为 no-op 而永久跳过，磁盘上永远补不上这次改动。
	std::string lastCommittedPayload;

	json config_json{ json() };
};
