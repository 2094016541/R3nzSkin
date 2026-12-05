#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "CheatManager.hpp"
#include "GUI.hpp"

#include <ranges>

#include "Memory.hpp"
#include "SkinDatabase.hpp"
#include "Utils.hpp"
#include "fnv_hash.hpp"
#include "heartbeat.hpp"
#include "imgui/imgui.h"

inline static void footer() noexcept
{
	using namespace std::string_literals;
	static const auto buildText{ "构建时间: "s + __DATE__ + " - " + __TIME__ };
	ImGui::Separator();
	ImGui::textUnformattedCentered(buildText.c_str());
	ImGui::textUnformattedCentered("Copyright (C) 2021-2024 R3nzTheCodeGOD");
}

static void changeTurretSkin(const std::int32_t skinId, const std::int32_t team) noexcept
{
	if (skinId == -1)
		return;

	const auto turrets{ cheatManager.memory->turretList };
	const auto player{ cheatManager.memory->localPlayer };

	// 	turrets 是 optional 特征码，localPlayer 在菜单早期也可能为空。
	if (!turrets || !turrets->list || turrets->length <= 0 || !player)
		return;

	const auto playerTeam{ player->get_team() };

	for (auto i{ 0u }; i < turrets->length; ++i) {
		if (const auto turret{ turrets->list[i] }; turret->get_team() == team) {
			if (playerTeam == team) {
				turret->get_character_data_stack()->base_skin.skin = skinId * 2;
				turret->get_character_data_stack()->update(true);
			} else {
				turret->get_character_data_stack()->base_skin.skin = skinId * 2 + 1;
				turret->get_character_data_stack()->update(true);
			}
		}
	}
}

// player 有效性探测。必须独立成函数：__try 不能与需要栈展开的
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

void GUI::render() noexcept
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

	std::call_once(set_font_scale, [&]
	{
		ImGui::GetIO().FontGlobalScale = cheatManager.config->fontScale;
	});


	static const auto vector_getter_skin = [](void* vec, const std::int32_t idx, const char** out_text) noexcept {
		const auto& vector{ *static_cast<std::vector<SkinDatabase::skin_info>*>(vec) };
		if (idx < 0 || idx > static_cast<std::int32_t>(vector.size())) return false;
		*out_text = idx == 0 ? "默认" : vector.at(idx - 1).skin_name.c_str();
		return true;
	};

	static const auto vector_getter_ward_skin = [](void* vec, const std::int32_t idx, const char** out_text) noexcept {
		const auto& vector{ *static_cast<std::vector<std::pair<std::int32_t, const char*>>*>(vec) };
		if (idx < 0 || idx > static_cast<std::int32_t>(vector.size())) return false;
		*out_text = idx == 0 ? "默认" : vector.at(idx - 1).second;
		return true;
	};

	static auto vector_getter_gear = [](void* vec, const std::int32_t idx, const char** out_text) noexcept {
		const auto& vector{ *static_cast<std::vector<const char*>*>(vec) };
		if (idx < 0 || idx > static_cast<std::int32_t>(vector.size())) return false;
		*out_text = vector[idx];
		return true;
	};

	static auto vector_getter_default = [](void* vec, const std::int32_t idx, const char** out_text) noexcept {
		const auto& vector{ *static_cast<std::vector<const char*>*>(vec) };
		if (idx < 0 || idx > static_cast<std::int32_t>(vector.size())) return false;
		*out_text = idx == 0 ? "默认" : vector.at(idx - 1);
		return true;
	};

	ImGui::Begin("R3nzSkin", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_AlwaysAutoResize);
	{
		ImGui::rainbowText();
		if (ImGui::BeginTabBar("TabBar", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_FittingPolicyScroll | ImGuiTabBarFlags_NoTooltip)) {
			if (playerUsable) {
				if (ImGui::BeginTabItem("本人")) {
					auto& values{ cheatManager.database->champions_skins[fnv::hash_runtime(player->get_character_data_stack()->base_skin.model.str)] };
					ImGui::Text("本人皮肤设置:");

					if (ImGui::Combo("当前皮肤", &cheatManager.config->current_combo_skin_index, vector_getter_skin, static_cast<void*>(&values), values.size() + 1))
						if (cheatManager.config->current_combo_skin_index > 0)
							player->change_skin(values[cheatManager.config->current_combo_skin_index - 1].model_name, values[cheatManager.config->current_combo_skin_index - 1].skin_id);

					const auto playerHash{ fnv::hash_runtime(player->get_character_data_stack()->base_skin.model.str) };
					if (const auto it{ std::ranges::find_if(cheatManager.database->specialSkins,
					[&skin = player->get_character_data_stack()->base_skin.skin, &ph = playerHash](const SkinDatabase::specialSkin& x) noexcept -> bool
						{
						   return x.champHash == ph && (x.skinIdStart <= skin && x.skinIdEnd >= skin);
						})
						}; it != cheatManager.database->specialSkins.end())
					{
						const auto stack{ player->get_character_data_stack() };
						gear = stack->base_skin.gear;

						if (ImGui::Combo("当前形态", &gear, vector_getter_gear, static_cast<void*>(&it->gears), it->gears.size())) {
							player->get_character_data_stack()->base_skin.gear = static_cast<std::int8_t>(gear);
							player->get_character_data_stack()->update(true);
						}
						ImGui::Separator();
					}

					if (ImGui::Combo("当前饰品皮肤", &cheatManager.config->current_combo_ward_index, vector_getter_ward_skin, static_cast<void*>(&cheatManager.database->wards_skins), cheatManager.database->wards_skins.size() + 1))
						cheatManager.config->current_ward_skin_index = cheatManager.config->current_combo_ward_index == 0 ? -1 : cheatManager.database->wards_skins.at(cheatManager.config->current_combo_ward_index - 1).first;
					footer();
					ImGui::EndTabItem();
				}
			}

			static std::int32_t temp_heroes_length = 0;
			if (heroListOk) temp_heroes_length = heroes->length;
			if (heroListOk && temp_heroes_length > 1)
			{
				if (ImGui::BeginTabItem("其他英雄")) {
					ImGui::Text("其他英雄皮肤设置:");
					std::int32_t last_team{ 0 };
					for (auto i{ 0u }; i < heroes->length; ++i) {
						const auto hero{ heroes->list[i] };

						if (hero == player)
						{
							continue;
						}


						const auto champion_name_hash{ fnv::hash_runtime(hero->get_character_data_stack()->base_skin.model.str) };
						if (champion_name_hash == FNV("PracticeTool_TargetDummy"))
						{
							temp_heroes_length = heroes->length - 1;
							continue;
						}

						const auto hero_team{ hero->get_team() };
						const auto is_enemy{ hero_team != my_team };

						if (last_team == 0 || hero_team != last_team) {
							if (last_team != 0)
								ImGui::Separator();
							if (is_enemy)
								ImGui::Text(" 敌方英雄");
							else
								ImGui::Text(" 友方英雄");
							last_team = hero_team;
						}

						auto& config_array{ is_enemy ? cheatManager.config->current_combo_enemy_skin_index : cheatManager.config->current_combo_ally_skin_index };
						const auto [fst, snd] { config_array.insert({ champion_name_hash, 0 }) };

						std::snprintf(this->str_buffer, sizeof(this->str_buffer), cheatManager.config->heroName ? "HeroName: [ %s ]##%X" : "PlayerName: [ %s ]##%X", cheatManager.config->heroName ? hero->get_character_data_stack()->base_skin.model.str : hero->get_name()->c_str(), reinterpret_cast<std::uintptr_t>(hero));

						auto& values{ cheatManager.database->champions_skins[champion_name_hash] };
						if (ImGui::Combo(str_buffer, &fst->second, vector_getter_skin, static_cast<void*>(&values), values.size() + 1))
							if (fst->second > 0)
								hero->change_skin(values[fst->second - 1].model_name, values[fst->second - 1].skin_id);
					}
					footer();
					ImGui::EndTabItem();
				}
			}

			if (ImGui::BeginTabItem("全局皮肤")) {
				ImGui::Text("全局皮肤设置:");
				if (ImGui::Combo("小兵皮肤", &cheatManager.config->current_combo_minion_index, vector_getter_default, static_cast<void*>(&cheatManager.database->minions_skins), cheatManager.database->minions_skins.size() + 1))
					cheatManager.config->current_minion_skin_index = cheatManager.config->current_combo_minion_index - 1;
				ImGui::Separator();
				if (ImGui::Combo("蓝色方防御塔皮肤", &cheatManager.config->current_combo_order_turret_index, vector_getter_default, static_cast<void*>(&cheatManager.database->turret_skins), cheatManager.database->turret_skins.size() + 1))
					changeTurretSkin(cheatManager.config->current_combo_order_turret_index - 1, 100);
				if (ImGui::Combo("红色方防御塔皮肤", &cheatManager.config->current_combo_chaos_turret_index, vector_getter_default, static_cast<void*>(&cheatManager.database->turret_skins), cheatManager.database->turret_skins.size() + 1))
					changeTurretSkin(cheatManager.config->current_combo_chaos_turret_index - 1, 200);
				ImGui::Separator();
				ImGui::Text("野怪皮肤设置:");
				for (auto& [name, name_hashes, skins] : cheatManager.database->jungle_mobs_skins) {
					std::snprintf(str_buffer, 256, "%s 皮肤", name);
					const auto [fst, snd]{ cheatManager.config->current_combo_jungle_mob_skin_index.insert({ name_hashes.front(), 0 }) };
					if (ImGui::Combo(str_buffer, &fst->second, vector_getter_default, &skins, skins.size() + 1))
						for (const auto& hash : name_hashes)
							cheatManager.config->current_combo_jungle_mob_skin_index[hash] = fst->second;
				}
				footer();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("日志")) {
				cheatManager.logger->draw();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("其它设置")) {
				ImGui::hotkey("菜单按键", cheatManager.config->menuKey);
				ImGui::Checkbox(cheatManager.config->heroName ? "按英雄名显示" : "按玩家名显示", &cheatManager.config->heroName);
				ImGui::Checkbox("彩虹文字", &cheatManager.config->rainbowText);
				ImGui::Checkbox("快捷换肤", &cheatManager.config->quickSkinChange);
				ImGui::hoverInfo("勾选后，无需打开菜单，用下面设置的按键即可切换皮肤。");

				if (cheatManager.config->quickSkinChange) {
					ImGui::Separator();
					ImGui::hotkey("上一个皮肤按键", cheatManager.config->previousSkinKey);
					ImGui::hotkey("下一个皮肤按键", cheatManager.config->nextSkinKey);
					ImGui::Separator();
				}

				// C8/M8: "Change Nick" 已移除。
				// 该功能经 AString__Assign 改写游戏自有字符串（指针+长度+容量三处），
				// 与换肤无关，却把写入面从 model/skin/gear 扩散到对象名字段。
				// 为收窄可检测面，此处不再提供入口。

				if (ImGui::Button("除本人外全部恢复默认")) {
					for (auto& val : cheatManager.config->current_combo_enemy_skin_index | std::views::values)
						val = 1;

					for (auto& val : cheatManager.config->current_combo_ally_skin_index | std::views::values)
						val = 1;

					for (auto i{ 0u }; i < heroes->length; ++i) {
						if (const auto hero{ heroes->list[i] }; hero != player)
							hero->change_skin(hero->get_character_data_stack()->base_skin.model.str, 0);
					}
				} ImGui::hoverInfo("把所有英雄（本人除外）的皮肤恢复为默认。");

				if (ImGui::Button("随机皮肤")) {
					for (auto i{ 0u }; i < heroes->length; ++i) {
						const auto hero{ heroes->list[i] };
						const auto championHash{ fnv::hash_runtime(hero->get_character_data_stack()->base_skin.model.str) };
						
						if (championHash == FNV("PracticeTool_TargetDummy"))
							continue;
						
						const auto skinCount{ cheatManager.database->champions_skins[championHash].size() };
						auto& skinDatabase{ cheatManager.database->champions_skins[championHash] };
						auto& config{ (hero->get_team() != my_team) ? cheatManager.config->current_combo_enemy_skin_index : cheatManager.config->current_combo_ally_skin_index };

						if (hero == player) {
							cheatManager.config->current_combo_skin_index = random(1ull, skinCount);
							hero->change_skin(skinDatabase[cheatManager.config->current_combo_skin_index - 1].model_name, skinDatabase[cheatManager.config->current_combo_skin_index - 1].skin_id);
						} else {
							auto& data{ config[championHash] };
							data = random(1ull, skinCount);
							hero->change_skin(skinDatabase[data - 1].model_name, skinDatabase[data - 1].skin_id);
						}
					}
				} ImGui::hoverInfo("随机更换所有英雄的皮肤。");

				ImGui::SliderFloat("字体缩放", &cheatManager.config->fontScale, 1.0f, 2.0f, "%.3f");
				if (ImGui::GetIO().FontGlobalScale != cheatManager.config->fontScale) {
					ImGui::GetIO().FontGlobalScale = cheatManager.config->fontScale;
				} ImGui::hoverInfo("调整菜单字体大小。");
				
				if (ImGui::Button("强制关闭"))
					cheatManager.hooks->uninstall();
				ImGui::hoverInfo("关闭后会返回重连界面。");
				ImGui::Text("帧率: %.0f FPS", ImGui::GetIO().Framerate);
				footer();
				ImGui::EndTabItem();
			}
			ImGui::EndTabBar();
		}
	}
	ImGui::End();
}
