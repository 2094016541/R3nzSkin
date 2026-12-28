#include <fstream>
#include <string>
#include <system_error>

#include <Windows.h>
#include <ShlObj.h>

#include "Json/json.hpp"

#include "CheatManager.hpp"
#include "Memory.hpp"
#include "Utils.hpp"
#include "heartbeat.hpp"

void Config::init() noexcept
{
	if (PWSTR pathToDocuments; SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &pathToDocuments))) {
		this->path = pathToDocuments;
		CoTaskMemFree(pathToDocuments);
	}

	this->path /= "R3nzSkin";
}

void Config::save() noexcept
{
	const auto player{ cheatManager.memory->localPlayer };
	std::error_code ec;
	std::filesystem::create_directory(this->path, ec);
	auto out{ std::ofstream(this->path / u8"R3nzSkin64")};

	if (!out.good())
		return;

	// 【2026-12-06 闪退修复】get_character_data_stack() 在字段偏移不可用时会返回
	// nullptr（见 SDK/AIBaseCommon.hpp 的 kMaxFieldOffset 守卫），而这里原来只判了
	// player 非空就链式解引用，于是：
	//   · 关闭菜单（Insert）-> save()  -> 空指针解引用
	//   · 该路径在 wndProc 里、**不在** handle_hotkey_seh 的保护范围内
	//   · 异常穿出窗口过程回到游戏消息循环 -> 对局直接断
	// 真机表现就是"按 Insert 关菜单"或"改完设置"时闪退。
	// 现在：先取 stack，判空再解引用；拿不到就不写这个键（其余设置照常保存）。
	if (player) {
		if (const auto stack{ player->get_character_data_stack() }; stack) {
			const auto model{ player->get_model_str() };
			if (model && model[0])
				config_json[std::string(model) + ".current_combo_skin_index"] = this->current_combo_skin_index;
		}
	}

	config_json["menuKey"] = this->menuKey.toString();
	config_json["nextSkinKey"] = this->nextSkinKey.toString();
	config_json["previousSkinKey"] = this->previousSkinKey.toString();
	config_json["heroName"] = this->heroName;
	config_json["raibowText"] = this->rainbowText;
	config_json["quickSkinChange"] = this->quickSkinChange;
	// 【2026-12-06】保存版本号。load() 靠它判断是否需要做一次性迁移；
	// 不写它的话每次启动都会重新迁移，用户手动关掉的快捷换肤会被反复打开。
	config_json["configVersion"] = 1;
	config_json["fontScale"] = this->fontScale;
	config_json["current_combo_ward_index"] = this->current_combo_ward_index;
	config_json["current_ward_skin_index"] = this->current_ward_skin_index;
	config_json["current_minion_skin_index"] = this->current_minion_skin_index;

	for (const auto& [fst, snd] : this->current_combo_ally_skin_index)
		config_json["current_combo_ally_skin_index"][std::to_string(fst)] = snd;

	for (const auto& [fst, snd] : this->current_combo_enemy_skin_index)
		config_json["current_combo_enemy_skin_index"][std::to_string(fst)] = snd;

	for (const auto& [fst, snd] : this->current_combo_jungle_mob_skin_index)
		config_json["current_combo_jungle_mob_skin_index"][std::to_string(fst)] = snd;

	out << config_json.dump();
	out.close();
}

std::int32_t Config::saved_skin_index_for_model(const char* model) const noexcept
{
	if (!model || !model[0])
		return 0;
	const auto key{ std::string(model) + ".current_combo_skin_index" };
	const auto it{ config_json.find(key) };
	if (it == config_json.end() || !it->is_number_integer())
		return 0;
	const auto v{ it->get<std::int32_t>() };
	return v < 0 ? 0 : v;
}

void Config::load() noexcept
{
	const auto player{ cheatManager.memory->localPlayer };
	auto in{ std::ifstream(this->path / u8"R3nzSkin64") };

	if (!in.good())
		return;

	if (json j{ json::parse(in, nullptr, false, true) }; j.is_discarded())
		return;
	else
		config_json = j;

	// 【2026-12-06】本次 load 是否做了迁移；为 true 时末尾写回文件。
	bool migrated{ false };

	// 【2026-12-06 闪退修复】同上：load() 在 applyHotkey/Search 早期被调用，
	// 那时字段偏移还没测出来，get_character_data_stack() 返回 nullptr。
	// 原来无条件链式解引用 -> 启动阶段就踩空。
	if (player) {
		if (const auto stack{ player->get_character_data_stack() }; stack) {
			const auto model{ player->get_model_str() };
			if (model && model[0])
				this->current_combo_skin_index =
					config_json.value(std::string(model) + ".current_combo_skin_index", 0);
		}
	}

	this->menuKey = KeyBind(config_json.value("menuKey", "INSERT").c_str());
	// 【2026-12-06】这两行的 fallback 必须与 Config.hpp 的成员默认值和 v2 迁移
	// 保持一致：nextSkinKey = PAGE_DOWN（下一个）、previousSkinKey = PAGE_UP
	// （上一个）。此前 fallback 写的是反向值，配置文件里缺这两个键时方向就错了。
	this->nextSkinKey = KeyBind(config_json.value("nextSkinKey", "PAGE_DOWN").c_str());
	this->previousSkinKey = KeyBind(config_json.value("previousSkinKey", "PAGE_UP").c_str());
	this->heroName = config_json.value("heroName", true);
	this->rainbowText = config_json.value("raibowText", false);
	// 【2026-12-06 按用户要求】快捷换肤默认开启，方向为：
	//   PageUp   = 上一个皮肤  (previousSkinKey)
	//   PageDown = 下一个皮肤  (nextSkinKey)
	//
	// 注意 default 参数只对**从未写过该键**的旧配置文件生效。
	// 用户机器上已有的 R3nzSkin64 里存的是 "quickSkinChange": false 和
	// 反向的键位，光改默认值不会生效，因此下面做了显式迁移（见 configVersion）。
	this->quickSkinChange = config_json.value("quickSkinChange", true);

	// ---------- 配置迁移 ----------
	// configVersion 缺省视为 0（本字段是 2026-12-06 才引入的）。
	//
	// v0 -> v1：把快捷换肤打开。
	// v1 -> v2：**校正按键方向**。
	//
	// 为什么必须有 v2：v1 把 nextSkinKey 绑成了 PAGE_UP，方向是反的
	// （PageUp 触发"下一个"）。只改默认值救不了已经写进文件的值 ——
	// 用户机器上已经有 "configVersion": 1 + 反向键位，必须显式再迁一次。
	//
	// 每个版本只执行一次；执行后写回，用户之后手动改键位不会被覆盖。
	{
		const auto version{ config_json.value("configVersion", 0) };
		if (version < 1) {
			this->quickSkinChange = true;
			config_json["configVersion"] = 1;
			config_json["quickSkinChange"] = true;
			r3nz_hb::log("config: migrated to v1 (quickSkinChange=on)");
			migrated = true;
		}
		if (version < 2) {
			// v2 才是最终方向：PageUp = 上一个，PageDown = 下一个。
			this->nextSkinKey = KeyBind(KeyBind::PAGE_DOWN);
			this->previousSkinKey = KeyBind(KeyBind::PAGE_UP);
			config_json["configVersion"] = 2;
			config_json["nextSkinKey"] = this->nextSkinKey.toString();
			config_json["previousSkinKey"] = this->previousSkinKey.toString();
			r3nz_hb::log("config: migrated to v2 (PageUp=previous, PageDown=next)");

			// 立刻落盘。否则本进程内改了内存里的值，但文件里还是旧的
			// configVersion，下次启动又会迁移一遍，用户手动改动会被覆盖。
			migrated = true;
		}
	}
	this->fontScale = config_json.value("fontScale", 1.0f);
	this->current_combo_ward_index = config_json.value("current_combo_ward_index", 0);
	this->current_ward_skin_index = config_json.value("current_ward_skin_index", -1);
	this->current_minion_skin_index = config_json.value("current_minion_skin_index", -1);

	const auto ally_skins{ config_json.find("current_combo_ally_skin_index") };
	if (ally_skins != config_json.end())
		for (const auto& it : ally_skins.value().items())
			this->current_combo_ally_skin_index[std::stoull(it.key())] = it.value().get<std::int32_t>();

	const auto enemy_skins{ config_json.find("current_combo_enemy_skin_index") };
	if (enemy_skins != config_json.end())
		for (const auto& it : enemy_skins.value().items())
			this->current_combo_enemy_skin_index[std::stoull(it.key())] = it.value().get<std::int32_t>();

	const auto jungle_mobs_skins{ config_json.find("current_combo_jungle_mob_skin_index") };
	if (jungle_mobs_skins != config_json.end())
		for (const auto& it : jungle_mobs_skins.value().items())
			this->current_combo_jungle_mob_skin_index[std::stoull(it.key())] = it.value().get<std::int32_t>();

	in.close();

	// 【2026-12-06】迁移结果立刻落盘。
	//
	// 不能调 save()：save() 会去读 localPlayer 的模型名来写按英雄分开的
	// skin index，而 load() 是在 Search 之前跑的，那时 player 通常为空。
	// 直接写 config_json 即可 —— 迁移只关心 configVersion / quickSkinChange
	// / 两个键位，这几个键在 config_json 里已经是最新值。
	if (migrated) {
		std::error_code ec;
		std::filesystem::create_directory(this->path, ec);
		auto out{ std::ofstream(this->path / u8"R3nzSkin64") };
		if (out.good()) {
			out << config_json.dump();
			out.close();
		}
	}
}

void Config::reset() noexcept
{
	this->menuKey = KeyBind(KeyBind::INSERT);
	this->nextSkinKey = KeyBind(KeyBind::PAGE_DOWN);
	this->previousSkinKey = KeyBind(KeyBind::PAGE_UP);
	this->heroName = true;
	this->rainbowText = true;
	this->quickSkinChange = true;
	this->fontScale = 1.0f;
	this->current_combo_skin_index = 0;
	this->current_combo_ward_index = 0;
	this->current_combo_minion_index = 0;
	this->current_minion_skin_index = -1;
	this->current_ward_skin_index = -1;
	this->current_combo_order_turret_index = 0;
	this->current_combo_chaos_turret_index = 0;
	this->current_combo_ally_skin_index.clear();
	this->current_combo_enemy_skin_index.clear();
	this->current_combo_jungle_mob_skin_index.clear();
}
