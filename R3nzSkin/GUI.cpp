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
#include "version.hpp"

// 【2026-12-07 按用户要求】页脚显示本仓库信息。
//
// 三行分别是：仓库地址 / 版本与构建时间 / 上游署名。
// 上游署名必须保留 —— 本项目是基于 R3nzTheCodeGOD/R3nzSkin 的二次开发，
// 去掉原作者署名为不尊重原作者的署名权。
//
// 仓库地址来自 git remote：https://github.com/2094016541/R3nzSkin
//
// 【2026-12-09 v1.1.0】页脚补上版本号。
//
// 原来第二行只有构建时间（__DATE__/__TIME__）。那份信息能区分两次构建，
// 但**不能告诉用户这是哪个发行版** —— 用户报"我这边有问题"时，
// 唯一能从界面读到的线索是一串编译时间戳，无法与发布包对应。
//
// kVersion 由 version.hpp 统一提供，与 VERSION 文件、proxy.rc 的
// FILEVERSION 三处必须保持一致（发版检查清单见 docs/33）。
inline static void footer() noexcept
{
	using namespace std::string_literals;
	static const auto buildText{ "构建时间: "s + __DATE__ + " - " + __TIME__ };

	ImGui::Separator();

	// 第一行：本仓库地址（醒目位置，用户要求"最底下的信息换成我的仓库"）
	ImGui::textUnformattedCentered("github.com/2094016541/R3nzSkin");

	// 第二行：版本号 + 构建时间
	ImGui::textUnformattedCentered((std::string{ r3nz_version::kVersion } + "  ·  国服适配版  ·  " + buildText).c_str());

	// 第三行：上游署名（基于 R3nzTheCodeGOD 的二次开发，保留）
	ImGui::textUnformattedCentered("Based on R3nzTheCodeGOD/R3nzSkin  ·  GPL-3.0");
}

// 【2026-12-07 移除】changeTurretSkin() 随小兵/防御塔/野怪换肤一并删除。
// 完整实现见 commit 70da1b5 之前的 git 历史。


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
		const char* model{ static_cast<const AIBaseCommon*>(playerRaw)->get_model_str() };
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
	// 【2026-12-06】模型名走实测偏移读取，不再依赖
	// stack->base_skin.model.str 这个结构体假设（真机已证明该假设不成立）。
	const char* playerModel{ (player && playerStack) ? player->get_model_str() : nullptr };
	const bool playerUsable{ playerModel != nullptr && probe_player_usable(player) };
	const bool heroListOk{ stackFieldsOk && heroes && heroes->list && heroes->length > 0 };
	const int my_team{ playerUsable ? player->get_team() : 100 };
	int gear{ playerStack ? playerStack->get_gear() : 0 };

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

	// 【2026-12-07 移除】三个取值器已删除，均无使用点：
	//   vector_getter_ward_skin   饰品/守卫换肤的控件（本次删除）
	//   vector_getter_default     小兵/蓝塔/红塔/野怪四个下拉框（本次删除）
	//   vector_getter_gear        形态下拉框——它在本轮之前就已经没有使用点了；
	//                             形态通过 Ctrl+5 切换，不走下拉框。
	// 炫彩用的是下面那个 vector_getter_skin（skin_info::chroma_names 版本）。
	//
	// 注：MSVC /W3 不对未使用的函数作用域 static lambda 报警，
	// 所以这几个不会以编译警告的形式暴露，只能靠人工核对。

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
			// 【2026-12-06 按用户要求重做】
			// 删掉「本人」与「其他英雄」两个标签页：
			//   · 用户只要改**自己**的皮肤，不需要改队友/敌人的
			//   · 少两个标签页 = 少两处会解引用 heroList 的地方
			//     （heroList 的特征码在国服 resolved=0，本来也用不了）
			// 现在只剩一个「全局皮肤」页，它就是"改我自己的皮肤"。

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
					// 【2027-01-02 issue #5】改走 resolve_skins：变身期间
					// （模型名是形态名）菜单仍然显示基础英雄的皮肤表，
					// 选中的皮肤序号也仍然落在基础英雄上。
					SkinDatabase::resolved_skins rs{};
					if (!cheatManager.database->resolve_skins(playerModel, rs)
						|| !rs.values || rs.values->empty()) {
						ImGui::TextDisabled("当前英雄没有可用的皮肤数据。");
						ImGui::TextDisabled("（模型名未匹配到皮肤表；请查看日志里的模型名）");
					} else {
						auto& values{ *rs.values };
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
								const auto model{ playerModel };
								if (model)
									player->change_skin(model, 0);
								// 【2026-12-28 issue #4】手动选回默认也要更新持久化记录，
								// 否则下次进游戏又会恢复成之前选过的皮肤。
								cheatManager.config->save();
							}
						}

						// 【2027-01-02 体验优化】两行说明，减少"复活后怎么又变回去"类困惑。
						ImGui::TextDisabled("提示：选「默认」= 原皮；死亡复活 / 开大变身约 0.3 秒后自动恢复所选皮肤。");
						ImGui::TextDisabled("快捷键 PageUp/PageDown 可直接切换皮肤（可在「其它设置」改键）。");

						// ================================================
						// 【2027-01-02 issue #7】炫彩说明
						//
						// 炫彩已经是皮肤列表里的**独立条目**（名称带「炫彩」，
						// 每个炫彩有自己的 skin_id，来自 Data Dragon 生成表，
						// 如奥恩「创乐之神」的 12~16 号），选中即换，无需额外操作。
						//
						// gear 型炫彩（skin_info::chroma_names，需 LCU 采集）当前
						// 没有数据源，9287 条里 chromas=0，列表恒为空。因此：
						//   1. 不再渲染"（该皮肤无炫彩数据）"——那是死分支的
						//      误导文案（issue #7 用户反馈）；
						//   2. 只有真有 chroma_names 数据时才渲染炫彩下拉框。
						// ================================================
						ImGui::TextDisabled("名称带「炫彩」的条目就是该皮肤的炫彩版，直接选择即可。");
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
									stackSafe->set_gear(gear);
									r3nz_hb::logv("global tab: applying chroma gear", "v", gear);
									stackSafe->update(true);
									cheatManager.config->save();
								}
							}
						}
					}
				}

				// 【2026-12-07 移除】小兵 / 蓝色方防御塔 / 红色方防御塔 / 野怪
				// 四组下拉框已删除。真机实测这些下发不生效（详见 doc 23/24/25），
				// 保留控件只会让用户以为"选了没反应"是 bug。
				// 现在菜单只提供英雄皮肤与炫彩。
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

				// 【2026-12-06 按用户要求删除】
				// 原来这里有两个按钮：「除本人外全部恢复默认」与「随机皮肤」。
				// 两者都要遍历 heroList 才能改别人的皮肤，而用户明确说
				// "我不需要修改其他人的皮肤"。删掉之后：
				//   · 少了一条会解引用 heroList 的路径（国服该特征码 resolved=0）
				//   · 少了 random(1,0) -> 下标 -1 的越界风险
				//   · 界面只剩"改我自己"这一件事，符合需求
				//
				// 保留一个只作用于自己的随机按钮：需求是"改自己的皮肤"，
				// 这个功能仍然属于该范围。
			if (playerUsable) {
				if (ImGui::Button("随机我的皮肤")) {
					// 【2027-01-02 issue #5】变身期间同样按 resolver 回表。
					SkinDatabase::resolved_skins rs{};
					if (cheatManager.database->resolve_skins(playerModel, rs)
						&& rs.values && !rs.values->empty()) {
						auto& vals{ *rs.values };
						const auto pick{ random(1ull, vals.size()) };
							cheatManager.config->current_combo_skin_index = static_cast<std::int32_t>(pick);
							player->change_skin(vals[pick - 1].model_name, vals[pick - 1].skin_id);
							// 【2026-12-28 issue #4】随机换肤也是一次手动选择，同步保存。
							cheatManager.config->save();
						}
					} ImGui::hoverInfo("只随机更换你自己英雄的皮肤。");
				}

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
