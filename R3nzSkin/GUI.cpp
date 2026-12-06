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

// 【2026-12-05 新增】对所有英雄统一下发皮肤。
//
// 为什么需要独立函数（而不是在 GUI 里内联循环）：
//   __try 不能与需要栈展开的 C++ 对象共存于同一函数（C2712），
//   而 GUI::render 里有 std::vector / std::string。
//
// 安全规则（每一条都来自真机事故）：
//   · heroList 为空直接返回，并写一次日志说明原因，而不是静默
//   · 每个 hero 指针判空
//   · change_skin 内部已有 offset 校验与幂等短路


void GUI::render() noexcept
{
	// 崩溃护栏在这里**不做 SEH**：调用方 Hooks::render() 已把本函数夹在
	// ImGui::NewFrame / EndFrame 之间，若在此处捕获访问冲突，
	// NewFrame 与 EndFrame 就不再成对，ImGui 状态机失衡后整条渲染链会静默死掉。
	// SEH 的边界放在帧之外（见 Hooks.cpp 的 build_menu_seh）。
	const auto player{ cheatManager.memory->localPlayer };
	const auto heroes{ cheatManager.memory->heroList };

	// 【2026-12-06 崩溃修复（关键）】
	// playerUsable 之前的定义是 `stackFieldsOk && probe_player_usable(player)`，
	// 但**后续每个分支又各自重新解引用** player->get_character_data_stack()：
	//   · 本人 tab          -> model.str / base_skin.skin / gear / update()
	//   · 其他英雄 tab      -> hero->get_character_data_stack()
	//   · 全局皮肤 tab      -> model.str / chroma / update()
	//   · 除本人恢复默认    -> hero->get_character_data_stack()->model.str
	//   · 随机皮肤          -> 同上
	// 只要 playerUsable 为 true 而**其它对象**的 stack 为空，或 probe 之后
	// 偏移被探针改写，这些链式解引用就会踩空。SEH 只能记一次日志，
	// 之后每帧继续撞同一个空指针 —— 真机表现为明显卡顿后闪退。
	//
	// 现在：入口处取一次 stack，判空后交给下面所有分支复用（stackSafe），
	// 并且所有 hero 侧访问都走 hero_stack_usable() 守卫。
	// 【2026-12-06 第二处崩溃修复】
	//
	// 上一版在这里写的是
	//     const auto playerStack{ stackFieldsOk ? player->get_character_data_stack() : nullptr };
	// 两个问题：
	//   1. player 本身可能是 nullptr，此时仍调用它的成员函数是未定义行为
	//      （即使当前实现不访问 this，也不能依赖这一点）；
	//   2. my_team / gear 是 static，用 playerUsable 初始化后**永久锁定**。
	//      首帧 playerUsable=false 时它们会一直是 100 / 0，后续即使玩家对象
	//      可用了也不会更新 —— 队伍判断错误，敌方/友方分组全乱。
	//
	// 现在：先判 player，再把 my_team / gear 从 static 改成普通局部变量
	// （每帧重取一次成本可忽略，而且必须重取：英雄可能在局内变身）。
	const bool stackFieldsOk{ AIBaseCommon::stack_offset_usable() };
	const auto playerStack{ (stackFieldsOk && player) ? player->get_character_data_stack() : nullptr };
	const bool playerUsable{ playerStack != nullptr && probe_player_usable(player) };
	const bool heroListOk{ stackFieldsOk && heroes && heroes->list && heroes->length > 0 };
	const int my_team{ playerUsable ? player->get_team() : 100 };
	int gear{ playerStack ? playerStack->base_skin.gear : 0 };

	// 所有 "player->get_character_data_stack()" 的调用点都改成这个缓存值；
	// 为空则整段玩家相关 UI 不渲染（见下面的 playerUsable 分支）。
	const auto stackSafe{ playerStack };

	// 【2026-12-06 可观测性】玩家对象不可用时，把三个关键前提各自的状态
	// 写一次日志。之前 GUI 侧 SEH 每帧触发却无法定位，就是因为缺这层信息。
	{
		static bool logged{ false };
		if (!logged) {
			logged = true;
			r3nz_hb::logv("GUI: player nonnull", "v", player ? 1 : 0);
			r3nz_hb::logv("GUI: stack offset usable", "v", stackFieldsOk ? 1 : 0);
			r3nz_hb::logv("GUI: playerStack nonnull", "v", playerStack ? 1 : 0);
			r3nz_hb::logv("GUI: playerUsable", "v", playerUsable ? 1 : 0);
			r3nz_hb::logv("GUI: heroListOk", "v", heroListOk ? 1 : 0);
			r3nz_hb::logv("GUI: stack offset", "off",
				static_cast<long long>(offsets::AIBaseCommon::CharacterDataStack));
		}
	}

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

	// 【2026-12-05 新增】炫彩名下拉框取值器。
	// vec 指向 skin_info::chroma_names（std::vector<std::string>）。
	// idx == 0 固定为"无炫彩"，表示不使用任何炫彩。
	static auto vector_getter_chroma = [](void* vec, const std::int32_t idx, const char** out_text) noexcept {
		const auto& vector{ *static_cast<std::vector<std::string>*>(vec) };
		if (idx < 0 || idx > static_cast<std::int32_t>(vector.size())) return false;
		*out_text = idx == 0 ? "无炫彩" : vector.at(idx - 1).c_str();
		return true;
	};

	ImGui::Begin("R3nzSkin", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_AlwaysAutoResize);
	{
		ImGui::rainbowText();
		if (ImGui::BeginTabBar("TabBar", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_FittingPolicyScroll | ImGuiTabBarFlags_NoTooltip)) {
			if (playerUsable) {
				if (ImGui::BeginTabItem("本人")) {
					auto& values{ cheatManager.database->champions_skins[fnv::hash_runtime(stackSafe->base_skin.model.str)] };
					ImGui::Text("本人皮肤设置:");

					if (ImGui::Combo("当前皮肤", &cheatManager.config->current_combo_skin_index, vector_getter_skin, static_cast<void*>(&values), values.size() + 1))
						if (cheatManager.config->current_combo_skin_index > 0)
							player->change_skin(values[cheatManager.config->current_combo_skin_index - 1].model_name, values[cheatManager.config->current_combo_skin_index - 1].skin_id);

					const auto playerHash{ fnv::hash_runtime(stackSafe->base_skin.model.str) };
					if (const auto it{ std::ranges::find_if(cheatManager.database->specialSkins,
					[&skin = stackSafe->base_skin.skin, &ph = playerHash](const SkinDatabase::specialSkin& x) noexcept -> bool
						{
						   return x.champHash == ph && (x.skinIdStart <= skin && x.skinIdEnd >= skin);
						})
						}; it != cheatManager.database->specialSkins.end())
					{
						gear = stackSafe->base_skin.gear;

						if (ImGui::Combo("当前形态", &gear, vector_getter_gear, static_cast<void*>(&it->gears), it->gears.size())) {
							stackSafe->base_skin.gear = static_cast<std::int8_t>(gear);
							stackSafe->update(true);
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

						// 【2026-12-06 崩溃修复】heroes->list[i] 可能为空（列表长度
						// 与实际元素数不同步是常见的瞬时状态）。原实现直接解引用
						// hero->get_character_data_stack()，空指针立刻踩空。
						if (!hero || hero == player)
						{
							continue;
						}

						// 每个 hero 的 stack 单独取、单独判空。偏移不可用时
						// get_character_data_stack() 返回 nullptr，这里直接跳过，
						// 绝不把 nullptr 交给下面的链式解引用。
						const auto heroStack{ hero->get_character_data_stack() };
						if (!heroStack)
							continue;

						const auto champion_name_hash{ fnv::hash_runtime(heroStack->base_skin.model.str) };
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

						// 【2026-12-05 修 0xC0000005】原实现无条件调 get_name()->c_str()。
						// get_name() 是 CLASS_GETTER_P，返回 const std::string*，
						// 内部读 offsets::GameObject::Name 这个偏移。国服该偏移
						// 未经验证，返回的可能不是有效 std::string —— 直接 ->c_str()
						// 就是访问冲突。真机 17:12:00 记录的 code=0xC0000005 正是此处。
						//
						// 现在优先用 model.str（来自 CharacterDataStack，已验证可用），
						// 只有在用户明确选择"按玩家名显示"且 get_name() 非空时才用玩家名。
						const char* display_name{ nullptr };
						if (cheatManager.config->heroName) {
							display_name = heroStack->base_skin.model.str;
						} else {
							const auto name_obj{ hero->get_name() };
							display_name = (name_obj && !name_obj->empty())
								? name_obj->c_str()
								: heroStack->base_skin.model.str;
						}
						if (!display_name)
							display_name = "?";

						std::snprintf(this->str_buffer, sizeof(this->str_buffer),
							cheatManager.config->heroName ? "HeroName: [ %s ]##%X" : "PlayerName: [ %s ]##%X",
							display_name, reinterpret_cast<std::uintptr_t>(hero));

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

				// ========================================================
				// 【2026-12-05 重做·用户要求】只改自己的皮肤 + 真实皮肤名
				//
				// 上一版这里放的是"所有英雄统一皮肤"，用 0..15 的占位标签
				// （"皮肤 5"），既不是用户要的功能，也没给出真实皮肤名。
				//
				// 现在：
				//   · 只作用于 localPlayer（自己的英雄）
				//   · 下拉框列出该英雄的全部真实皮肤名
				//     数据来自 R3nzSkin/SkinTable.gen.hpp（Data Dragon 16.23.1
				//     zh_CN，9287 条，含中文名），随 DLL 编译，无运行时依赖
				//   · 不依赖 heroList，也不依赖特征码
				// ========================================================
				ImGui::Separator();

				if (!playerUsable) {
					ImGui::TextDisabled("未取得玩家对象，无法列出皮肤。");
					// 【2026-12-06】把"为什么取不到"直接在界面上说清楚，
					// 不用再去翻日志区分三种完全不同的原因。
					switch (AIBaseCommon::offset_state()) {
					case AIBaseCommon::stack_offset_state::unresolved:
						ImGui::TextDisabled("原因: CharacterDataStack 偏移未解析（SIG_CHARDATASTACK 未命中）");
						break;
					case AIBaseCommon::stack_offset_state::out_of_range:
						ImGui::TextDisabled("原因: 偏移疑似非字段偏移（当前值 0x%llX），等待 stack probe 重新测量",
							static_cast<unsigned long long>(offsets::AIBaseCommon::CharacterDataStack));
						break;
					default:
						ImGui::TextDisabled("原因: 偏移在范围内但玩家对象暂不可读（可能还没进对局）");
						break;
					}
					ImGui::TextDisabled("若持续出现，请查看日志里的 stack probe 行。");
				} else {
					const auto champHash{
						fnv::hash_runtime(stackSafe->base_skin.model.str) };
					auto& values{ cheatManager.database->champions_skins[champHash] };

					if (values.empty()) {
						ImGui::TextDisabled("当前英雄没有可用的皮肤数据。");
						ImGui::TextDisabled("（模型名未匹配到皮肤表；请查看日志里的模型名）");
					} else {
						ImGui::Text("我的皮肤（%zu 款）:", values.size());

						if (ImGui::Combo("##my_skin", &cheatManager.config->current_combo_skin_index,
							vector_getter_skin, static_cast<void*>(&values),
							static_cast<int>(values.size()) + 1)) {
							const auto idx{ cheatManager.config->current_combo_skin_index };
							if (idx > 0 && static_cast<std::size_t>(idx) <= values.size()) {
								const auto& pick{ values[idx - 1] };
								r3nz_hb::log("global tab: applying skin to self");
								player->change_skin(pick.model_name, pick.skin_id);
								cheatManager.config->save();
							} else {
								// 选回"默认"：用英雄自身模型名 + skin 0
								const auto model{ stackSafe->base_skin.model.str };
								if (model)
									player->change_skin(model, 0);
							}
						}

						// ================================================
						// 【2026-12-05 新增】炫彩选择
						//
						// 游戏里"炫彩"不是独立的 skin id，而是同一个皮肤下的
						// gear 序号（CharacterDataStack::base_skin.gear）。
						// 所以选炫彩 = 在当前皮肤上改 gear 并触发 update。
						//
						// chroma_names 由 LCU 采集（tools/datamine/lcu_fetch_skins.py）
						// 提供；未采集时该列表为空，控件显示"（该皮肤无炫彩数据）"。
						// ================================================
						const auto selIdx{ cheatManager.config->current_combo_skin_index };
						if (selIdx > 0 && static_cast<std::size_t>(selIdx) <= values.size()) {
							auto& pick{ values[selIdx - 1] };
							if (pick.has_chromas()) {
								ImGui::Text("炫彩（%zu 款）:", pick.chroma_names.size());
								if (ImGui::Combo("##my_chroma",
									&cheatManager.config->current_combo_chroma_index,
									vector_getter_chroma,
									static_cast<void*>(&pick.chroma_names),
									static_cast<int>(pick.chroma_names.size()) + 1)) {
									const auto cIdx{ cheatManager.config->current_combo_chroma_index };
									// gear = -1 表示不使用炫彩；否则 gear = 序号-1
									const auto gear{
										cIdx <= 0 ? static_cast<std::int8_t>(-1)
										          : static_cast<std::int8_t>(cIdx - 1) };
									stackSafe->base_skin.gear = gear;
									r3nz_hb::logv("global tab: applying chroma gear", "v", gear);
									stackSafe->update(true);
									cheatManager.config->save();
								}
							} else {
								ImGui::TextDisabled("（该皮肤无炫彩数据）");
							}
						}
					}
				}

				ImGui::Separator();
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

				// 【2026-12-06 崩溃修复】这两个按钮原来完全不判 heroListOk：
				// 即使 heroes 为 nullptr 也照样执行 `for (i < heroes->length)`，
				// 打开「其它设置」标签页点一下就是访问冲突。
				// 另外每个 hero 的 stack 也要单独判空。
				if (ImGui::Button("除本人外全部恢复默认")) {
					for (auto& val : cheatManager.config->current_combo_enemy_skin_index | std::views::values)
						val = 1;

					for (auto& val : cheatManager.config->current_combo_ally_skin_index | std::views::values)
						val = 1;

					for (auto i{ 0u }; heroListOk && i < heroes->length; ++i) {
						const auto hero{ heroes->list[i] };
						if (!hero || hero == player)
							continue;
						if (const auto st{ hero->get_character_data_stack() }; st)
							hero->change_skin(st->base_skin.model.str, 0);
					}
				} ImGui::hoverInfo("把所有英雄（本人除外）的皮肤恢复为默认。");

				if (ImGui::Button("随机皮肤")) {
					for (auto i{ 0u }; heroListOk && i < heroes->length; ++i) {
						const auto hero{ heroes->list[i] };
						if (!hero)
							continue;

						const auto st{ hero->get_character_data_stack() };
						if (!st)
							continue;

						const auto championHash{ fnv::hash_runtime(st->base_skin.model.str) };

						if (championHash == FNV("PracticeTool_TargetDummy"))
							continue;

						const auto skinCount{ cheatManager.database->champions_skins[championHash].size() };
						// 【2026-12-06】空表时 skinCount==0，random(1,0) 返回 0，
						// 随后 skinDatabase[-1] 越界。必须先判空表。
						if (skinCount == 0)
							continue;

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
