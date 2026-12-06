#pragma once

#include <cstdint>
#include <filesystem>
#include <map>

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

	// 【2026-12-05】炫彩选择（0 = 无炫彩，>0 = chroma_names 的下标 + 1）。
	// 对应游戏里的 CharacterDataStack::base_skin.gear。
	std::int32_t current_combo_chroma_index{ 0 };

	// minion
	std::int32_t current_combo_minion_index{ 0 };
	std::int32_t current_minion_skin_index{ -1 };

	// ward
	std::int32_t current_combo_ward_index{ 0 };
	std::int32_t current_ward_skin_index{ -1 };

	// turrets, don't save them in config
	std::int32_t current_combo_order_turret_index{ 0 };
	std::int32_t current_combo_chaos_turret_index{ 0 };

	// other champions
	std::map<std::uint64_t, std::int32_t> current_combo_ally_skin_index;
	std::map<std::uint64_t, std::int32_t> current_combo_enemy_skin_index;

	// jungle mobs
	std::map<std::uint64_t, std::int32_t> current_combo_jungle_mob_skin_index;
private:
	std::filesystem::path path;
	json config_json{ json() };
};
