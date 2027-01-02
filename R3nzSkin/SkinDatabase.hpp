#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "fnv_hash.hpp"
 
class SkinDatabase {
public:
	class skin_info {
	public:
		const char* model_name;
		std::string skin_name;
		std::int32_t skin_id;

		// 【2026-12-05】炫彩支持。
		// 每个皮肤可以带若干炫彩；chroma_name 为空表示该皮肤没有炫彩数据。
		// 数据来自 LCU（tools/datamine/lcu_fetch_skins.py），未采集时为空。
		std::vector<std::string> chroma_names;

		[[nodiscard]] bool has_chromas() const noexcept { return !this->chroma_names.empty(); }
	};

	// 【2026-12-07 移除】jungle_mob_skin_info 类已删除。
	// 它只用于 jungle_mobs_skins 表，而该表随野怪换肤一并移除。

	class specialSkin {
	public:
		std::uint64_t champHash;
		std::int32_t skinIdStart;
		std::int32_t skinIdEnd;
		std::vector<const char*> gears;
	};

	void load() noexcept;

	// ===================================================================
	// 【2027-01-02 issue #5】形态模型解析（变身英雄的皮肤跟随）
	//
	// 变身类英雄（豹女/蜘蛛/龙女/纳尔/凯隐）开大后，游戏会把栈顶记录换成
	// 形态模型名（NidaleeCougar / EliseSpider / ShyvanaDragon / GnarBig /
	// KaynRhaast / KaynAssassin），并按服务端皮肤重置。此时按形态模型名
	// 直接查 champions_skins 必然落空（表键是基础英雄名）。
	//
	// 解析顺序：
	//   1. 按模型名直接查表（未变身时命中，行为与以前完全一致）；
	//   2. 落空时按「最长前缀」回表：经典皮肤条目的 model_name 即基础
	//      英雄模型名，形态名 = 基础名 + 后缀（如 Nidalee + Cougar）。
	//      要求基础名 ≥3 字符且严格短于形态名，避免把英雄本身误判成形态。
	//
	// champion_hash 是基础英雄的 FNV 哈希，供 Config 里按英雄存皮肤序号
	// 的两张 map（ally/enemy）使用 —— 变身期间配置键必须仍是基础英雄。
	// ===================================================================
	struct resolved_skins {
		std::vector<skin_info>* values{ nullptr };   // 基础英雄的皮肤表（非空）
		std::uint64_t champion_hash{ 0 };            // 基础英雄模型名的 FNV
	};
	[[nodiscard]] bool resolve_skins(const char* model, resolved_skins& out) noexcept;

	// 【2026-12-06 新增】把皮肤表里所有会**显示**的字符填进 out。
	//
	// 为什么需要它：字体字形集原本是「常用简体 2500 字 + 一段手写的界面用字」。
	// 皮肤名来自 Data Dragon（9287 条），里面大量用字不在常用字表里，
	// 例如「黑帮狂花」的「帮」—— 真机上就渲染成了「？？狂花」。
	//
	// 手写补字永远补不全（9287 条名字 + 173 个英雄名），所以改成从数据里
	// 自动收集：遍历 champions_skins 的 skin_name、英雄中文名、小兵/防御塔/
	// 野怪/饰品名，把每个 UTF-8 码点交给 out。
	//
	// out 的接口刻意做成"接受一个码点"的回调，而不是直接返回 ImGui 类型 ——
	// SkinDatabase 不应该依赖 ImGui，字体那侧在 Hooks.cpp 里接。
	//
	// 调用时机：必须在 load_generated_table() 之后（皮肤表已填充）。
	void collect_display_glyphs(const std::function<void(unsigned int)>& out) const noexcept;

	// 不依赖任何特征码的内置皮肤表（championManager / translateString 缺失时使用）。
	void load_builtin_fallback() noexcept;

	// 【2026-12-05 新增】从编译期生成的真实皮肤表填充 champions_skins。
	//
	// 数据来源：R3nzSkin/SkinTable.gen.hpp（Data Dragon 16.23.1 / zh_CN，
	// 9287 条，173 英雄，含真实中文皮肤名）。生成器：
	// tools/datamine/gen_skin_table.py
	//
	// 为什么优先用它而不是游戏内枚举：
	//   · load() 的内存枚举依赖 championManager + translateString，
	//     这两条在国服都是占位特征码（hits=0），拿不到任何东西；
	//   · 这份表随 DLL 编译进来，零运行时依赖、零网络请求。
	// load() 若内存枚举成功，会用更准确的运行时数据覆盖它。
	void load_generated_table() noexcept;

	std::map<std::uint64_t, std::vector<skin_info>> champions_skins;
	// 【2026-12-07 移除】小兵 / 防御塔 / 野怪 / 饰品四类换肤已删除，
	// 对应的数据表一并移除：
	//   wards_skins / ward_name_pool   （饰品与守卫）
	//   minions_skins                  （小兵）
	//   turret_skins                   （防御塔）
	//   jungle_mobs_skins + jungle_mob_skin_info 类（野怪）
	// 真机实测这四类下发不生效，菜单控件也已删除。
	// 完整实现（含这些表的内容）见 commit 70da1b5 之前的 git 历史。


	std::vector<specialSkin> specialSkins{
		{ FNV("Katarina"), 29, 36, { "Dagger 1", "Dagger 2", "Dagger 3", "Dagger 4", "Dagger 5", "Dagger 6" }},
		{ FNV("Renekton"), 26, 32, { "Head off", "Head on", "Fins", "Ultimate" } },
		{ FNV("MissFortune"), 16, 16, { "Scarlet fair", "Zero hour", "Royal arms", "Starswarm" } },
		{ FNV("Ezreal"), 5, 5, { "Level 1", "Level 2", "Level 3" } }
	};
};
