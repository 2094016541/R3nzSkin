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

	class jungle_mob_skin_info {
	public:
		const char* name;
		std::vector<std::uint64_t> name_hashes;
		std::vector<const char*> skins;
	};

	class specialSkin {
	public:
		std::uint64_t champHash;
		std::int32_t skinIdStart;
		std::int32_t skinIdEnd;
		std::vector<const char*> gears;
	};

	void load() noexcept;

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
	std::vector<std::pair<std::uint32_t, const char*>> wards_skins;

	// wards_skins 第二项是 const char*，需要一块比它活得久的存储。
	// 用 deque 而不是 vector：push_back 不会让已有元素的地址失效。
	std::deque<std::string> ward_name_pool;
	
	std::vector<const char*> minions_skins{
		"Minion", "Summer Minion",
		"Project Minion", "Snowdown Minion",
		"Draven Minion", "Star Guardian Minion",
		"Arcade Minion", "Snowdown 2 Minion",
		"Odyssey Minion", "Mouse Minion", "Arcane Minion"
	};

	std::vector<const char*> turret_skins{
		"Default Order Turret", "Default Chaos Turret",
		"Snow Order Turret", "Snow Chaos Turret",
		"Twisted Treeline Order Turret", "Twisted Treeline Chaos Turret",
		"URF Order Turret", "URF Chaos Turret",
		"Arcade Turret",
		"Temple of Lily and Lotus Turret",
		"Arcane Order Turret", "Arcane Chaos Turret",
		"Butcher's Bridge Order Turret", "Butcher's Bridge Chaos Turret",
		"Howling Abyss Order Turret", "Howling Abyss Chaos Turret"
	};

	std::vector<jungle_mob_skin_info> jungle_mobs_skins{
		{
			"Baron",
			{ FNV("SRU_Baron") },
			{ "Baron", "Snowdown Baron", "Championship Baron", "Lunar Revel Baron", "MSI Baron", "Odyssey Baron", "Championship Birthday Baron", "Ruined King Baron" }
		},
		{
			"Blue",
			{ FNV("SRU_Blue") },
			{ "Blue", "Dark Blue", "Pool Party Blue", "Ruined King Blue" }
		},
		{
			"Red",
			{ FNV("SRU_Red") },
			{ "Red", "Pool Party Red", "Ruined King Red" }
		},
		{
			"Scuttle",
			{ FNV("Sru_Crab") },
			{ "Scuttle", "Halloween Light Scuttle", "Halloween Dark Scuttle", "Ruined King Scuttle" }
		},
		{
			"Krug",
			{ FNV("SRU_Krug"), FNV("SRU_KrugMini"), FNV("SRU_KrugMiniMini") },
			{ "Krug", "Dark Krug" }
		},
		{
			"Razorbeak",
			{ FNV("SRU_Razorbeak"), FNV("SRU_RazorbeakMini") },
			{ "Razorbeak", "Chicken Razorbeak" }
		}
	};

	std::vector<specialSkin> specialSkins{
		{ FNV("Katarina"), 29, 36, { "Dagger 1", "Dagger 2", "Dagger 3", "Dagger 4", "Dagger 5", "Dagger 6" }},
		{ FNV("Renekton"), 26, 32, { "Head off", "Head on", "Fins", "Ultimate" } },
		{ FNV("MissFortune"), 16, 16, { "Scarlet fair", "Zero hour", "Royal arms", "Starswarm" } },
		{ FNV("Ezreal"), 5, 5, { "Level 1", "Level 2", "Level 3" } }
	};
};
