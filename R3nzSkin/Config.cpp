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
#include "config_write_throttle.hpp"

namespace {

	// ========================================================================
	//  写盘原子性：临时文件 + 同目录原子替换。
	//
	// 问题（实测）：save() 直接 ofstream(target) 打开最终文件，ofstream 默认
	// 带 trunc —— **打开瞬间文件就被清空**（实测 377 -> 0 字节），内容是在之后
	// 才写回的。这个窗口里若进程被崩溃/强杀/断电打断，磁盘上留下的是 0 字节或
	// 半截 JSON，即"配置被写坏"。
	//
	// 现在：先写同目录下的 <name>.tmp，写完 close 释放句柄，再用 MoveFileExW
	// (MOVEFILE_REPLACE_EXISTING) 一次性替换目标。任何一步失败都删掉临时文件、
	// **目标文件保持原内容不动** —— 最坏情况是"这次改动没生效"，而不是"配置没了"。
	//
	// 为什么一定同卷：临时文件与目标在**同一个目录**（this->path），所以必然
	// 同一卷，MoveFileExW 走的是 rename 而非 copy+delete，不存在跨卷截断。
	//
	// 开关：R3NZSKIN_CONFIG_ATOMIC_WRITE，默认开启；置 0/false/n 回到旧直写路径
	// （运行时回滚，不需要重建 DLL）。
	//
	// 单变量纪律：这里只改"字节怎么落到磁盘"，不改 JSON 字段、不改路径、不改
	// 加载兼容、不改按英雄持久化语义（docs/47）、不改任何调用点、不改写盘时机与次数。
	// ========================================================================

	[[nodiscard]] bool atomic_write_enabled() noexcept
	{
		return r3nz_config_path::env_flag_default_on(r3nz_config_path::kEnvAtomicWrite);
	}

	[[nodiscard]] std::filesystem::path temp_path_for(const std::filesystem::path& target)
	{
		std::filesystem::path tmp{ target };
		tmp += r3nz_config_path::kTempFileSuffix;
		return tmp;
	}

	// 临时文件 -> 目标文件的原子替换。失败时清理临时文件，目标保持原样。
	//
	// 返回是否真的替换成功：调用方要用它决定"能不能更新上次落盘快照"。
	// 提交失败却更新快照，会让下一次被误判成 no-op 而永久跳过。
	[[nodiscard]] bool commit_temp_file(const std::filesystem::path& tmp,
	                                    const std::filesystem::path& target) noexcept
	{
		if (!::MoveFileExW(tmp.c_str(), target.c_str(),
		                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
			std::error_code ec;
			std::filesystem::remove(tmp, ec);
			return false;
		}
		return true;
	}

} // namespace

void Config::init() noexcept
{
	if (PWSTR pathToDocuments; SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &pathToDocuments))) {
		this->path = pathToDocuments;
		CoTaskMemFree(pathToDocuments);
	}

	this->path /= r3nz_config_path::kDirName;
}

void Config::save() noexcept
{
	const auto player{ cheatManager.memory->localPlayer };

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

	// ========================================================================
	//  dirty 判定：这次的字节和磁盘上已有的一样，就不写。
	//
	// 到此为止 payload 已经在 config_json 里组装完（上面的字段赋值一个没少、
	// 顺序没变），下面只是决定"要不要把它落盘"。判定读的是**将要写出的
	// 同一份 dump()**，不是某个摘要 —— 所以不存在"摘要相同内容不同"的空间。
	//
	// 短路顺序（有意）：
	//   1. 开关关闭                 -> 写（回到旧行为）
	//   2. 本进程从没写成功过       -> 写（lastCommittedPayload 为空）
	//   3. payload != 上次成功的字节 -> 写（最常见：用户真的改了设置）
	//   4. 前三步都说"可能可以跳过"时，才去读一遍磁盘逐字节确认
	//      —— 见 config_write_throttle.hpp 里"为什么必须比对磁盘"的说明。
	// ========================================================================
	const auto payload{ config_json.dump() };
	const bool throttleOn{ r3nz_write_throttle::enabled() };
	const auto target{ this->path / r3nz_config_path::kFileName };
	if (throttleOn && !this->lastCommittedPayload.empty()
	    && this->lastCommittedPayload == payload
	    && r3nz_write_throttle::file_matches(target, payload)) {
		// 可证明的 no-op：目标文件已经是这份字节，再写一次只会改 mtime。
		return;
	}

	std::error_code ec;
	std::filesystem::create_directory(this->path, ec);
	// 原子写：打开的是同目录临时文件 <name>.tmp，而不是最终文件 —— 这样
	// 「打开即截断」落在临时文件上，目标文件在整个写入期间保持旧内容完整。
	// 写完 close 后再用 MoveFileExW 原子替换（见 commit_temp_file）。
	// 开关关闭时 sink == target，行为与改动之前逐字一致。
	const bool atomicWrite{ atomic_write_enabled() };
	const auto sink{ atomicWrite ? temp_path_for(target) : target };
	auto out{ std::ofstream(sink) };

	if (!out.good()) {
		if (atomicWrite) {
			std::error_code rmEc;
			std::filesystem::remove(sink, rmEc);
		}
		// 写失败：**不更新** lastCommittedPayload，下一次照样会尝试写。
		return;
	}

	out << payload;
	out.close();

	// 提交：临时文件原子替换目标文件。
	// 失败时不抛（save() 是 noexcept，且在 wndProc / 热键路径上），
	// 只是保留上一份完整配置 —— 旧行为在这一步已经把目标写坏了。
	//
	// 只有**确实落盘成功**才更新快照：提交失败时快照若跟着变，下一次会被判成
	// no-op 而永久跳过，磁盘永远补不上。
	if (atomicWrite) {
		if (!commit_temp_file(sink, target))
			return;
	} else if (!out.good()) {
		// 直写路径的失败信号只能靠流状态；坏掉就不认这次落盘。
		return;
	}

	if (throttleOn)
		this->lastCommittedPayload = payload;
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
	auto in{ std::ifstream(this->path / r3nz_config_path::kFileName) };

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
		const auto target{ this->path / r3nz_config_path::kFileName };
		// 同一变量的第二个写点：迁移落盘也走临时文件 + 原子替换。
		// 这里不修的话有一条真实的数据丢失路径：迁移写坏（半截 JSON 但
		// size>0）-> 旧文件被当成可用的配置 -> 下次启动读到坏内容。
		//
		// 同时记录这次迁移是否真的落盘成功：成功才更新 lastCommittedPayload，
		// 否则下一次 save() 会把"没写上"当成已写而跳过写盘。
		const bool atomicWrite{ atomic_write_enabled() };
		const auto sink{ atomicWrite ? temp_path_for(target) : target };
		const auto migratePayload{ config_json.dump() };
		bool migratedToDisk{ false };
		auto out{ std::ofstream(sink) };
		if (out.good()) {
			out << migratePayload;
			out.close();
			migratedToDisk = atomicWrite ? commit_temp_file(sink, target) : out.good();
		}
		else if (atomicWrite) {
			std::error_code rmEc;
			std::filesystem::remove(sink, rmEc);
		}
		if (migratedToDisk && r3nz_write_throttle::enabled())
			this->lastCommittedPayload = migratePayload;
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
