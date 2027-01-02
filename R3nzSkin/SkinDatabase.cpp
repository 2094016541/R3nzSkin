#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <ranges>
#include <string>
#include <utility>

#include "CheatManager.hpp"
#include "SkinDatabase.hpp"
#include "fnv_hash.hpp"
#include "heartbeat.hpp"

// 编译期生成的真实皮肤表（Data Dragon 16.23.1 / zh_CN）。
// 由 tools/datamine/gen_skin_table.py 产出，随 DLL 一起编译，零运行时依赖。
#include "SkinTable.gen.hpp"

// 【2026-12-05 新增】用编译期生成的真实皮肤表填充 champions_skins。
//
// 表来自 R3nzSkin/SkinTable.gen.hpp（Data Dragon 16.23.1 / zh_CN）。
// 每行形如：
//     { "Annie", "黑暗之女", 3, "安妮梦游仙境", -1, "" }
// 一条皮肤一行；若将来补上炫彩，同一皮肤的炫彩会以 chroma_index>=0 追加。
//
// 关键点：
//   · 用 fnv::hash_runtime(champion_key) 作为 map 键，与 Hooks::init 里
//     "player->get_character_data_stack()->base_skin.model.str" 的哈希一致
//     —— 英雄 key 就是游戏里的模型名（Annie / MasterYi / MonkeyKing …）。
//   · model_name 存的是这张表里的常量字符串，生命周期等于模块，可安全
//     交给 change_skin。
//   · skin_id 直接来自 Data Dragon 的 skin num，正是 change_skin 需要的值。
void SkinDatabase::load_generated_table() noexcept
{
	// 避免重复填充：本函数只在 load() 结束时调用一次，
	// 但 load() 可能因重入被调多次，这里做幂等保护。
	static bool loaded{ false };
	if (loaded)
		return;
	loaded = true;

	// 清掉兜底表留下的少量条目，改为完整表
	this->champions_skins.clear();

	int entries{ 0 };
	int chromaEntries{ 0 };

	// 表是"皮肤行 + 紧随其后的若干炫彩行"这种顺序，
	// 所以用一个指针记住最近加入的那个 skin_info，
	// 后续 chroma_index >= 0 的行追加到它身上。
	skin_info* lastInfo{ nullptr };

	for (int i{ 0 }; i < skin_table::kSkinEntryCount; ++i) {
		const auto& e{ skin_table::kSkinTable[i] };

		if (e.chroma_index < 0) {
			const auto hash{ fnv::hash_runtime(e.champion_key) };

			skin_info info{};
			info.model_name = e.champion_key;
			info.skin_name = e.skin_name;
			info.skin_id = e.skin_id;

			auto& bucket{ this->champions_skins[hash] };
			bucket.push_back(std::move(info));
			lastInfo = &bucket.back();
			++entries;
			continue;
		}

		// 炫彩行：挂到最近那个皮肤上。
		// 若表顺序被破坏（前一行不是皮肤），丢弃而不是挂错地方。
		if (!lastInfo)
			continue;
		if (e.chroma_name && e.chroma_name[0]) {
			lastInfo->chroma_names.emplace_back(e.chroma_name);
			++chromaEntries;
		}
	}

	r3nz_hb::logv("SkinDatabase::load_generated_table entries", "n", entries);
	r3nz_hb::logv("SkinDatabase::load_generated_table chromas", "n", chromaEntries);
	r3nz_hb::logv("SkinDatabase::load_generated_table champions", "n",
		static_cast<long long>(this->champions_skins.size()));
}

void SkinDatabase::load() noexcept
{
	// ====================================================================
	// 【2026-12-05 关键修复】本函数原来是整条换肤链上**第一个硬崩溃点**。
	//
	// 它无条件做两件事：
	//   1. 遍历 cheatManager.memory->championManager->champions
	//   2. 对每个皮肤名调用 cheatManager.memory->translateString(...)
	//
	// 而这两条依赖的特征码在国服都是 [SIG_*_CN] 占位、从未命中：
	//   · SIG_CHAMPIONMGR  -> championManager 为 nullptr
	//   · SIG_TRANSLATESTR -> translateString 为 nullptr
	//
	// 后果不是"换肤不生效"，而是**直接崩/挂死**：
	//   · championManager 为空 -> 解引用 0 附近 -> 0xc0000005
	//   · translateString 为空 -> 调用地址 0 -> 立刻访问冲突
	// 真机/受控宿主实测都停在 "init_imgui: loading skin database" 之后再无下文，
	// 正是因为这里抛出异常却没有出口，把 Present 的初始化路径整条断掉。
	//
	// 现在：先判空。缺任一依赖就跳过"从内存枚举皮肤"这条路，
	// 但**保留一条不依赖任何特征码的内置兜底**，让菜单与换肤仍然可用。
	// ====================================================================
	const auto championManager{ cheatManager.memory->championManager };
	const auto translateString{ cheatManager.memory->translateString };

	const bool canEnumerate{ championManager != nullptr && translateString != nullptr };

	r3nz_hb::logv("SkinDatabase::load canEnumerate", "v", canEnumerate ? 1 : 0);

	if (!canEnumerate) {
		r3nz_hb::log("SkinDatabase::load: missing championManager/translateString -> using generated table");
		// 【2026-12-05】优先用编译期真实皮肤表（9287 条、真实中文名），
		// 只有它为空时才退到那 7 条最小兜底。
		this->load_generated_table();
		if (this->champions_skins.empty()) {
			r3nz_hb::log("SkinDatabase::load: generated table empty -> builtin fallback");
			this->load_builtin_fallback();
		}
		return;
	}

	for (const auto& champion : championManager->champions) {
		if (!champion)
			continue;

		std::vector<std::int32_t> skins_ids;

		for (auto i{ 0 }; i < champion->skins.size; ++i) {
			if (!champion->skins.list)
				break;
			skins_ids.push_back(champion->skins.list[i].skin_id);
		}

		std::ranges::sort(skins_ids);

		std::map<std::string, std::int32_t> temp_skin_list;
		for (const auto& i : skins_ids) {
			const auto skin_display_name{ std::string("game_character_skin_displayname_") + champion->champion_name.str + "_" + std::to_string(i) };
			const auto translated{ translateString(skin_display_name.c_str()) };
			if (!translated)
				continue;
			auto skin_display_name_translated{ i > 0 ? std::string(translated) : std::string(champion->champion_name.str) };

			if (skin_display_name_translated == skin_display_name)
				continue;

			if (const auto it{ temp_skin_list.find(skin_display_name_translated) }; it == temp_skin_list.end()) {
				temp_skin_list[skin_display_name_translated] = 1;
			} else {
				skin_display_name_translated.append(" Chroma " + std::to_string(it->second));
				it->second = it->second + 1;
			}

			const auto champ_name{ fnv::hash_runtime(champion->champion_name.str) };
			this->champions_skins[champ_name].push_back({ champion->champion_name.str, skin_display_name_translated, i });

			if (i == 7 && champ_name == FNV("Lux")) {
				this->champions_skins[champ_name].push_back({ "LuxAir", "Elementalist Air Lux", i });
				this->champions_skins[champ_name].push_back({ "LuxDark", "Elementalist Dark Lux", i });
				this->champions_skins[champ_name].push_back({ "LuxFire", "Elementalist Fire Lux", i });
				this->champions_skins[champ_name].push_back({ "LuxIce", "Elementalist Ice Lux", i });
				this->champions_skins[champ_name].push_back({ "LuxMagma", "Elementalist Magma Lux", i });
				this->champions_skins[champ_name].push_back({ "LuxMystic", "Elementalist Mystic Lux", i });
				this->champions_skins[champ_name].push_back({ "LuxNature", "Elementalist Nature Lux", i });
				this->champions_skins[champ_name].push_back({ "LuxStorm", "Elementalist Storm Lux", i });
				this->champions_skins[champ_name].push_back({ "LuxWater", "Elementalist Water Lux", i });
			} else if (i == 6 && champ_name == FNV("Sona")) {
				this->champions_skins[champ_name].push_back({ "SonaDJGenre02", "DJ Sona 2", i });
				this->champions_skins[champ_name].push_back({ "SonaDJGenre03", "DJ Sona 3", i });
			}
		}
	}

	// 【2026-12-07 移除】守卫/饰品皮肤枚举循环已删除。
	//
	// 它原先通过 translateString 把 game_character_skin_displayname_SightWard_N
	// 翻译成中文名并填入 wards_skins，供饰品换肤的下拉框使用。
	// 饰品换肤随四类下发一并移除，这段枚举不再有消费方。
	//
	// 【必须保留的经验】原循环的 512 次上限不能丢：translateString 若返回空
	// 或"永不重复"的翻译结果，无上限会变成死循环并把初始化永久卡住。
	// 将来若恢复此功能，务必保留该上限。

	r3nz_hb::logv("SkinDatabase::load done champions", "n", static_cast<long long>(this->champions_skins.size()));
}

// ---------------------------------------------------------------------------
// 内置兜底皮肤表：**不依赖任何特征码**。
//
// 为什么需要它：国服 15 条特征码全是占位，championManager 与 translateString
// 都拿不到。若 load() 因此直接放弃，champions_skins 就是空的，
// GUI 的"当前皮肤"下拉框只会有"默认"一项 —— 换肤在菜单层面就无路可走。
//
// 这里放一份常见英雄的最小皮肤表（模型名 + 皮肤 id），全部是游戏资源里
// 长期稳定的公开标识（模型名与 skin id 都是客户端常量，不随版本变动）。
// 用户选中后走的是同一条 player->change_skin(model, skin_id) 通路。
//
// 注意：这是**降级路径**，不是替代方案。特征码补齐后 load() 会走正常枚举，
// 那份数据更完整（含中文皮肤名、炫彩、特殊形态）。
// ---------------------------------------------------------------------------
// 【2026-12-06 新增】收集皮肤表里所有会显示的字符，供字体字形集使用。
//
// 背景：字体范围原本是「常用简体 2500 字 + 一段手写界面用字」。皮肤名来自
// Data Dragon（9287 条），大量用字不在常用字表内 —— 真机上「黑帮狂花」的
// 「帮」渲染成了「？」，用户看到的正是「？？狂花」。
//
// 手写补字不可行（9287 条名字），所以从数据里自动收集。这里做 UTF-8 解码，
// 把每个码点交给回调；调用方是 Hooks.cpp 的字体初始化，它转交给
// ImFontGlyphRangesBuilder::AddText（该函数接受 UTF-8 字符串）或直接 AddChar。
//
// 解码必须是**严格**的：皮肤表是编译期常量、UTF-8 一定合法，但一旦哪天表里
// 混入坏字节，宽松解码会产出垃圾码点，字形集里塞进无意义区间。
// 所以遇到非法序列就跳过该字节，不猜测长度。
// ---------------------------------------------------------------------------
namespace {

	// 把 UTF-8 串逐码点喂给 out。返回处理的码点个数（仅用于日志）。
	int for_each_utf8_codepoint(const char* s, const std::function<void(unsigned int)>& out) noexcept
	{
		if (!s || !out)
			return 0;

		int count{ 0 };
		const auto* p{ reinterpret_cast<const unsigned char*>(s) };

		while (*p) {
			unsigned int cp{ 0 };
			int extra{ 0 };

			if (*p < 0x80) {                     // 0xxxxxxx
				cp = *p;
				extra = 0;
			} else if ((*p & 0xE0) == 0xC0) {    // 110xxxxx 10xxxxxx
				cp = *p & 0x1F;
				extra = 1;
			} else if ((*p & 0xF0) == 0xE0) {    // 1110xxxx 2 continuations
				cp = *p & 0x0F;
				extra = 2;
			} else if ((*p & 0xF8) == 0xF0) {    // 11110xxx 3 continuations
				cp = *p & 0x07;
				extra = 3;
			} else {
				++p;                              // 非法首字节：跳过
				continue;
			}

			// 续字节必须都是 10xxxxxx，且不能越过串尾。
			bool valid{ true };
			for (int i{ 1 }; i <= extra; ++i) {
				if ((p[i] & 0xC0) != 0x80) { valid = false; break; }
				cp = (cp << 6) | (p[i] & 0x3F);
			}
			if (!valid) { ++p; continue; }

			// 拒绝代理区与超出 Unicode 的码点：它们不可能有字形。
			if (cp >= 0xD800 && cp <= 0xDFFF) { p += extra + 1; continue; }
			if (cp > 0x10FFFF) { p += extra + 1; continue; }

			out(cp);
			++count;
			p += extra + 1;
		}

		return count;
	}

} // namespace

void SkinDatabase::collect_display_glyphs(const std::function<void(unsigned int)>& out) const noexcept
{
	int chars{ 0 };

	// ---- 英雄：中文名 + 每一条皮肤名 ----
	for (const auto& [hash, vec] : this->champions_skins) {
		(void)hash;
		for (const auto& info : vec) {
			// model_name 是英文/ASCII，不需要进字形集。
			chars += for_each_utf8_codepoint(info.skin_name.c_str(), out);
			for (const auto& chroma : info.chroma_names)
				chars += for_each_utf8_codepoint(chroma.c_str(), out);
		}
	}

	// 【2026-12-07 移除】小兵 / 防御塔 / 野怪 / 饰品四类换肤已删除，
	// 对应的数据表（minions_skins / turret_skins / jungle_mobs_skins /
	// wards_skins）一并移除，这里不再遍历它们。
	// 这些名字本来就是英文或中文固定词，对字形集没有贡献。

	// ---- 特殊皮肤的形态名（卡特匕首、雷克顿头部等）----
	for (const auto& sp : this->specialSkins)
		for (const auto* gearName : sp.gears)
			chars += for_each_utf8_codepoint(gearName, out);

	r3nz_hb::logv("SkinDatabase::collect_display_glyphs", "codepoints", static_cast<long long>(chars));
}

// ---------------------------------------------------------------------------
void SkinDatabase::load_builtin_fallback() noexcept
{
	struct entry_t { const char* model; std::int32_t skin; const char* name; };

	// 只放"模型名与皮肤 id 确定且一眼能看出来"的几组，
	// 便于真机肉眼判断换肤是否生效（选一个与原皮差异极大的皮肤）。
	static const entry_t kEntries[] = {
		{ "Ahri",    1,  "九尾妖狐 经典" },
		{ "Ahri",    2,  "九尾妖狐 极地雪狐" },
		{ "Ahri",    3,  "九尾妖狐 玉衡星" },
		{ "Ashe",    1,  "寒冰射手 经典" },
		{ "Ashe",    2,  "寒冰射手 极地游侠" },
		{ "Garen",   1,  "德玛西亚之力 经典" },
		{ "Garen",   2,  "德玛西亚之力 钢铁军团" },
		{ "Lux",     1,  "光辉女郎 经典" },
		{ "Lux",     2,  "光辉女郎 魔法少女" },
		{ "MasterYi",1,  "无极剑圣 经典" },
		{ "MasterYi",2,  "无极剑圣 刺客" },
		{ "Annie",   1,  "黑暗之女 经典" },
		{ "Annie",   2,  "黑暗之女 哥特萝莉" },
		{ "Ryze",    1,  "符文法师 经典" },
		{ "Ryze",    2,  "符文法师 部落图腾" },
	};

	for (const auto& e : kEntries) {
		const auto champ_name{ fnv::hash_runtime(e.model) };
		// 显式构造：skin_info 含 std::string，用花括号初始化列表在
		// construct_at 的重载解析里会失败（MSVC 14.5x + /std:c++latest）。
		skin_info info{};
		info.model_name = e.model;
		info.skin_name = e.name;
		info.skin_id = e.skin;
		this->champions_skins[champ_name].push_back(std::move(info));
	}

	// 【2026-12-07 移除】饰品/守卫皮肤填充已删除（ward_name_pool /
	// wards_skins 随四类换肤一并移除）。
	// 完整实现见 commit 70da1b5 之前的 git 历史。
}

// ===========================================================================
// 【2027-01-02 issue #5】形态模型解析
// ===========================================================================
// 未变身时按模型名直接查表，行为与直接 champions_skins[hash] 完全一致；
// 查不到（变身形态模型名）时按最长前缀回表，返回基础英雄的皮肤表。
// 只读遍历（173 个英雄 × 1 个经典条目），仅在直接查表落空时发生，
// 变身英雄每 50ms 门控一次，成本可忽略。
// ===========================================================================
bool SkinDatabase::resolve_skins(const char* model, resolved_skins& out) noexcept
{
	out.values = nullptr;
	out.champion_hash = 0;

	if (!model || !model[0])
		return false;

	const auto modelHash{ fnv::hash_runtime(model) };
	const auto it{ this->champions_skins.find(modelHash) };
	if (it != this->champions_skins.end() && !it->second.empty()) {
		out.values = &it->second;
		out.champion_hash = modelHash;
		return true;
	}

	// ---- 最长前缀回表：形态模型名 = 基础英雄名 + 形态后缀 ----
	const std::size_t mlen{ std::strlen(model) };
	std::vector<skin_info>* best{ nullptr };
	std::uint64_t bestHash{ 0 };
	std::size_t bestLen{ 0 };

	for (auto& kv : this->champions_skins) {
		if (kv.second.empty())
			continue;

		// 经典皮肤（skin_id == 0）条目的 model_name 就是基础英雄模型名；
		// 个别英雄没有 0 号条目时退回第一条。
		const skin_info* base{ nullptr };
		for (const auto& si : kv.second) {
			if (si.skin_id == 0) { base = &si; break; }
		}
		if (!base) base = &kv.second.front();
		if (!base->model_name)
			continue;

		const std::size_t blen{ std::strlen(base->model_name) };
		// 基础名至少 3 字符，且必须严格短于形态名（形态 = 基础 + 后缀），
		// 否则任何已存在的英雄名都会把自己误判成"自己的形态"。
		if (blen < 3 || blen >= mlen)
			continue;
		if (std::strncmp(model, base->model_name, blen) != 0)
			continue;
		if (blen > bestLen) {
			bestLen = blen;
			bestHash = kv.first;
			best = &kv.second;
		}
	}

	if (!best)
		return false;

	out.values = best;
	out.champion_hash = bestHash;
	return true;
}
