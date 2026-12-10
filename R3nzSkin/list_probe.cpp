// list_probe.cpp -- measure the three ManagerTemplate<T>* globals at runtime.
//
// WHY THIS EXISTS
//   SIG_HEROLIST, SIG_MINIONLIST and SIG_TURRETLIST are all resolved=0 on the CN
//   client (see r3nz_sig.log). Their offsets stay 0, so memory->heroList,
//   memory->minionList and memory->turretList stay nullptr, and every loop that
//   skins other champions, minions, turrets or jungle mobs is skipped by its
//   `haveHeroes` / `haveMinions` guard.
//
//   The full signature strings cannot be ported by guessing: the CN binary is
//   ACE-packed and its code is encrypted on disk (compare_disk_vs_runtime.py:
//   15/15 and 16/16 bytes differ from what the live process executes), so the
//   exact byte sequences can only be obtained from the live process.
//
// WHAT A ManagerTemplate<T> LOOKS LIKE
//   class ManagerTemplate {
//     PAD(0x8)                 // +0x00 vtable-ish / owner back-pointer
//     T** list;                // +0x08
//     std::int32_t length;     // +0x10
//     std::int32_t capacity;   // +0x14
//   };
//
//   So a valid instance satisfies:
//     - list is a readable pointer
//     - 0 < length <= 4096        (a match has at most a few hundred objects)
//     - capacity >= length
//     - list[0] .. list[min(length,N)-1] are readable pointers
//     - those pointers are heap addresses (above the module image)
//
// HOW THE SEARCH WORKS
//   A global ManagerTemplate<T>* lives in the module's data section as an
//   8-byte pointer. Rather than pattern-matching code that references it, we
//   walk the module's writable data sections and test every 8-byte aligned
//   slot as if it were the global. That is the same idea as the shape fallback
//   in memory.cpp, but validated structurally instead of by game_state.
//
//   To separate the three lists we use the first element:
//     - heroes:   element->get_character_data_stack() yields a champion model
//                 that hashes onto the compiled skin table
//     - turrets:  model name starts with "Turret" (e.g. Turret_T1_C_01_A)
//     - minions:  anything else that is a model-shaped string
//
//   A slot is accepted only when its element model string is model-shaped, so
//   a wrong slot cannot poison the pointer we hand to the skinning loops.

#include <Windows.h>
#include <cstdint>
#include <cstring>

#include "CheatManager.hpp"
#include "fnv_hash.hpp"
#include "heartbeat.hpp"
#include "memory.hpp"
#include "SDK/AIBaseCommon.hpp"

namespace list_probe {

	// Sanity bounds for a ManagerTemplate instance.
	static constexpr std::int32_t kMaxLength{ 4096 };

	// How many elements to validate before trusting a candidate list.
	static constexpr std::int32_t kSampleCount{ 4 };

	struct list_info {
		void*        global_slot{ nullptr };   // address of the global pointer
		std::uint8_t* object{ nullptr };       // the ManagerTemplate instance
		void**       items{ nullptr };
		std::int32_t length{ 0 };
		std::int32_t capacity{ 0 };
		char         sample[64]{};             // first element's model name
		int          kind{ 0 };                // 1=hero 2=minion 3=turret
	};

	// Is [p, p+n) committed and readable?
	static bool readable(std::uintptr_t p, std::size_t n) noexcept
	{
		if (p < 0x10000ull)
			return false;
		MEMORY_BASIC_INFORMATION mbi{};
		if (::VirtualQuery(reinterpret_cast<LPCVOID>(p), &mbi, sizeof(mbi)) != sizeof(mbi))
			return false;
		if (mbi.State != MEM_COMMIT)
			return false;
		if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))
			return false;
		const auto end{ reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize };
		return p + n <= end;
	}

	// 【2026-12-07】守卫/饰品/特效对象识别。
	//
	// 为什么需要单独一步：`SRU_` 是野怪前缀，但守卫类对象同样以 `SRU_` 开头
	// （真机实测 `SRU_FaeLightWardPad`）。只用前缀判定会把整个守卫与饰品体系
	// 都当成"野怪列表"装进 minionList，进而对着眼位去写小兵皮肤。
	//
	// 判定依据全部来自本项目日志里**真实出现过**的样本名，不臆造：
	//   SRU_FaeLightWardPad      守卫眼位底座（pid=15052 / 7088 / 3044 均出现）
	//   TestCubeRender           训练模式假人（pid=15052 / 7088 / 3044）
	//   TestCubeRender10Vision   训练模式视野方块（Hooks.cpp 中已有同名 FNV 分支）
	//   post_distortion          后处理对象（pid=15052，len=1）
	//   AlphaTestReferenceValue  材质参数块（pid=3044，len=1）
	//
	// 形态判据（兜底，覆盖尚未观察到的同类对象）：
	//   含 "Ward" / "Trinket" / "Sight" / "Vision" -> 饰品与视野类
	//   以 "TestCube" 开头                          -> 训练模式物体
	//   不含 '_' 且首字母小写                       -> 引擎/后处理参数（非游戏单位）
	//
	// 注意：这里只做**排除**。是否真正列入小兵/野怪仍由后面的 Minion/SRU_ 前缀
	// 决定 —— 绝不放宽成"排除完剩下的都算小兵"，那正是上一轮修掉的缺陷。
	static bool is_ward_or_effect(const char* name) noexcept
	{
		if (!name || !name[0])
			return true;

		static const char* const kBadSubstrings[]{
			"Ward", "Trinket", "Sight", "Vision",
			"distortion", "AlphaTest", "TestCube",
		};
		for (const auto bad : kBadSubstrings) {
			if (std::strstr(name, bad))
				return true;
		}

		// 引擎/后处理参数对象：全小写驼峰且不含下划线（如 post_distortion）。
		// 真实单位名一定含下划线（Minion_* / SRU_* / Turret_*）。
		if (!std::strchr(name, '_') && name[0] >= 'a' && name[0] <= 'z')
			return true;

		return false;
	}

	// Read a model string out of an AIBaseCommon-like object and classify it.
	// Returns 0 when the object does not expose a model-shaped string.
	//
	// 【2026-12-06 关键修正】CharacterDataStack 是对象的**内联字段**：
	//   块地址 = obj + stackOff        （SIG_PLAYER 的 add rdi,imm32 算的就是这个）
	//   块内 base_skin 位置 = baseSkinOff（探针实测，SDK 默认 0x18）
	//   块内 model 的 AString = { str, len, cap }，str 指向模型名
	//
	// 旧实现写死 stack+0x18，且把 obj+stackOff 的第一个字段当指针再解引用。
	// 现在两处都按实测值走。
	static int classify_object(std::uint8_t* obj, std::uint64_t stackOff,
		std::uint64_t baseSkinOff, char* out, std::size_t outSize) noexcept
	{
		if (!obj || outSize < 8)
			return 0;

		__try {
			// Object must at least be readable far enough to hold the field.
			if (!readable(reinterpret_cast<std::uintptr_t>(obj) + stackOff,
				baseSkinOff + 0x30))
				return 0;

			const auto stack{ obj + stackOff };
			const auto str{ *reinterpret_cast<const char* const*>(stack + baseSkinOff) };
			if (!str)
				return 0;
			const auto sp{ reinterpret_cast<std::uintptr_t>(str) };
			if (!readable(sp, 4))
				return 0;

			int seen{ 0 };
			for (; seen < 48; ++seen) {
				if (!readable(sp + seen, 1))
					return 0;
				const char c{ str[seen] };
				if (c == 0)
					break;
				const bool ok{ (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
					|| (c >= '0' && c <= '9') || c == '_' };
				if (!ok)
					return 0;
			}
			if (seen < 3 || seen >= 48)
				return 0;

			const std::size_t copy{ static_cast<std::size_t>(seen) };
			const std::size_t limit{ copy < (outSize - 1) ? copy : (outSize - 1) };
			std::memcpy(out, str, limit);
			out[limit] = 0;

			// 【2026-12-07 修复】分类必须按模型名精确判定，不能"剩下的都算小兵"。
			//
			// 事故：真机把场景对象列表误判成小兵列表 ——
			//   list probe: INSTALLED MINIONLIST len=13 sample=TestCubeRender
			// `TestCubeRender` 是训练模式假人，不是小兵。拿这个列表去换肤，
			// 小兵当然不变，因为循环遍历的是完全不相干的对象。
			//
			// 分类规则：
			//   Turret*  -> 塔
			//   Minion*  -> 小兵
			//   SRU_*    -> 野怪
			//   其他     -> 交给调用方用皮肤表判英雄；若也不是英雄，就当未知对象丢弃
			if (std::strncmp(out, "Turret", 6) == 0)
				return 3;
			if (std::strncmp(out, "Minion", 6) == 0)
				return 2;
			if (std::strncmp(out, "SRU_", 4) == 0)
				return 2;

			// 返回 2 让调用方继续走"查皮肤表细化成英雄"的路径。
			// 若查表也失败，调用方会把 kind 保留为 2 —— 那里再判一次
			// 是否真的是 Minion/SRU_，不是就丢弃。
			return 2;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			return 0;
		}
	}

	// Validate a ManagerTemplate candidate. Pure SEH body, POD locals only.
	static bool check_manager(void* objectRaw, std::uint64_t stackOff,
		std::uint64_t baseSkinOff, list_info& info) noexcept
	{
		if (!objectRaw)
			return false;

		const auto object{ static_cast<std::uint8_t*>(objectRaw) };

		__try {
			if (!readable(reinterpret_cast<std::uintptr_t>(object), 0x18))
				return false;

			const auto items{ *reinterpret_cast<void***>(object + 0x08) };
			const auto length{ *reinterpret_cast<const std::int32_t*>(object + 0x10) };
			const auto capacity{ *reinterpret_cast<const std::int32_t*>(object + 0x14) };

			if (!items)
				return false;
			if (length <= 0 || length > kMaxLength)
				return false;
			if (capacity < length)
				return false;
			if (!readable(reinterpret_cast<std::uintptr_t>(items),
				static_cast<std::size_t>(kSampleCount) * sizeof(void*)))
				return false;

			// Sample a few elements: every one must be a readable pointer.
			const std::int32_t sample{ length < kSampleCount ? length : kSampleCount };
			for (std::int32_t i{ 0 }; i < sample; ++i) {
				const auto elem{ items[i] };
				if (!elem)
					return false;
				if (!readable(reinterpret_cast<std::uintptr_t>(elem), 0x40))
					return false;
			}

			// First element decides the kind and proves the layout.
			char model[64]{};
			const int kind{ classify_object(static_cast<std::uint8_t*>(items[0]),
				stackOff, baseSkinOff, model, sizeof(model)) };
			if (kind == 0)
				return false;

			info.object = object;
			info.items = items;
			info.length = length;
			info.capacity = capacity;
			info.kind = kind;
			std::memcpy(info.sample, model, sizeof(info.sample));
			info.sample[sizeof(info.sample) - 1] = 0;
			return true;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
	}

	// Enumerate the module's writable, non-executable data sections.
	struct range { std::uintptr_t lo, hi; };

	static int data_ranges(range* out, int maxOut) noexcept
	{
		const auto module{ ::GetModuleHandleW(nullptr) };
		if (!module)
			return 0;

		const auto dos{ reinterpret_cast<PIMAGE_DOS_HEADER>(module) };
		if (dos->e_magic != IMAGE_DOS_SIGNATURE)
			return 0;
		const auto nt{ reinterpret_cast<PIMAGE_NT_HEADERS>(
			reinterpret_cast<std::uint8_t*>(module) + dos->e_lfanew) };
		if (nt->Signature != IMAGE_NT_SIGNATURE)
			return 0;

		const auto base{ reinterpret_cast<std::uintptr_t>(module) };
		const auto section{ IMAGE_FIRST_SECTION(nt) };
		int count{ 0 };

		for (int i{ 0 }; i < nt->FileHeader.NumberOfSections && count < maxOut; ++i) {
			const auto& s{ section[i] };
			const bool writable{ (s.Characteristics & IMAGE_SCN_MEM_WRITE) != 0 };
			const bool executable{ (s.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0 };
			if (!writable || executable)
				continue;
			const auto size{ s.Misc.VirtualSize ? s.Misc.VirtualSize : s.SizeOfRawData };
			if (size < sizeof(void*))
				continue;
			out[count].lo = base + s.VirtualAddress;
			out[count].hi = out[count].lo + size;
			++count;
		}
		return count;
	}

} // namespace list_probe

// 【2026-12-07 卡顿修复】真正的扫描体，跑在**后台线程**上。
//
// 为什么必须离开渲染线程：真机 pid=3044 实测这段耗时 3.7 秒
// （21:47:11.188 BEGIN -> 21:47:15.069 DONE），期间游戏画面完全卡住。
// 它原本被 render() 直接同步调用。
//
// 这里只做扫描 + 写 offsets::global::*，不碰 ImGui / D3D 的任何状态，
// 因此可以安全地脱离渲染线程运行。
static void run_list_probe_async() noexcept
{
	auto& mem{ *cheatManager.memory };
	const auto stackOff{ offsets::AIBaseCommon::CharacterDataStack };
	const auto baseSkinOff{ AIBaseCommon::base_skin_offset() };

	list_probe::range ranges[16]{};
	const int rangeCount{ list_probe::data_ranges(ranges, 16) };
	if (rangeCount == 0) {
		r3nz_hb::log("list probe: no writable data sections found");
		::InterlockedExchange(&mem.listProbeRunning, 0);
		return;
	}

	{
		char detail[128]{};
		wsprintfA(detail, "ranges=%d stackOff=0x%I64X (async tid=%lu)",
			rangeCount, static_cast<unsigned long long>(stackOff),
			static_cast<unsigned long>(::GetCurrentThreadId()));
		r3nz_hb::log("list probe: BEGIN", detail);
	}

	int scanned{ 0 };
	int heroHits{ 0 };
	int minionHits{ 0 };
	int turretHits{ 0 };

	// Captured candidates, best (largest length) wins per kind.
	list_probe::list_info bestHero{};
	list_probe::list_info bestMinion{};
	list_probe::list_info bestTurret{};

	for (int r{ 0 }; r < rangeCount; ++r) {
		const auto lo{ ranges[r].lo };
		const auto hi{ ranges[r].hi };
		for (auto slot{ lo }; slot + sizeof(void*) <= hi; slot += sizeof(void*)) {
			void* candidate{ nullptr };
			__try {
				candidate = *reinterpret_cast<void* const*>(slot);
			}
			__except (EXCEPTION_EXECUTE_HANDLER) {
				continue;
			}
			if (!candidate)
				continue;
			++scanned;

			list_probe::list_info info{};
			if (!list_probe::check_manager(candidate, stackOff, baseSkinOff, info))
				continue;

			info.global_slot = reinterpret_cast<void*>(slot);

			// Refine "model-shaped" into hero / minion / turret.
			if (info.kind == 2) {
				const auto hash{ fnv::hash_runtime(info.sample) };
				const auto it{ cheatManager.database->champions_skins.find(hash) };
				if (it != cheatManager.database->champions_skins.end() && !it->second.empty()) {
					bool exact{ false };
					for (const auto& si : it->second) {
						if (si.model_name && std::strcmp(si.model_name, info.sample) == 0) {
							exact = true;
							break;
						}
					}
					if (exact)
						info.kind = 1;
				}

				// 【2026-12-07 修复】细化后仍是 kind=2 的，必须匹配小兵/野怪的
				// 模型名前缀，否则丢弃。这是本轮"小兵换肤失效"的根因修复：
				//
				// 事故：真机把场景对象列表当成了小兵列表 ——
				//   list probe: INSTALLED MINIONLIST len=13 sample=TestCubeRender
				// `TestCubeRender` 是训练模式假人，不是小兵。换肤循环遍历的
				// 全是无关对象，小兵当然不变。
				//
				// 为什么用前缀而不用虚表 isLaneMinion()：
				//   虚表索引 0xEB 来自外服，国服 vtable 布局未必相同。
				//   调错索引会跳到无效代码，SEH 不一定能救（跳转本身不产生异常，
				//   是执行到坏指令后才崩）。相比之下前缀判定失败只是"少装一个列表"，
				//   代价小得多。
				//
				// 前缀依据：LoL 的小兵模型名是 Minion_*（如 Minion_BlueMelee），
				// 野怪是 SRU_*。这两个前缀在历次 list_probe 真机日志里都能看到
				// SRU_ 的实例（SRU_FaeLightWardPad），Minion 由同一命名体系推得。
				// 若真机上 Minion 前缀不成立，日志会出现
				// `rejected unknown kind=2 sample=...`，届时按实际样本改这里即可 ——
				// 日志已经把样本名打出来了，不需要再猜。
				if (info.kind == 2) {
					// 【2026-12-07 二次修复】SRU_ 不能整片当野怪。
					//
					// 事故：真机 pid=7088 / pid=3044 两局都装出了
					//   list probe: INSTALLED MINIONLIST len=8 rva=0x1CD41C8
					// 其首元素是 `SRU_FaeLightWardPad` —— 这是**守卫眼位的底座**，
					// 不是野怪。它之所以被接收，只因为 `SRU_` 前缀被整片放行。
					//
					// 结果：minionList 指向"场景/特效对象列表"。与此同时
					//   WARN no minion/jungle list installed = False
					// 让上一轮的验证看起来是**成功**的 —— 这是比装错列表更糟的
					// 假安全：判据说好，实际全是无关对象。
					//
					// 排除项按"已经在本项目日志里真实出现过"的名字与形态来写，
					// 不臆造未观察到的模型名：
					//   SRU_*WardPad / *Ward*    眼位底座、真眼、侦查守卫
					//   *Trinket*                饰品（蓝/黄/红）
					//   TestCubeRender*          训练模式假人与课程方块
					//   post_distortion 等        后处理/特效对象（无 _ 的驼峰名）
					if (list_probe::is_ward_or_effect(info.sample)) {
						static int skippedWard{ 0 };
						if (++skippedWard <= 8) {
							char sk[160]{};
							wsprintfA(sk, "rejected ward/effect sample=%s len=%ld",
								info.sample, static_cast<long>(info.length));
							r3nz_hb::log("list probe: candidate rejected", sk);
						}
						continue;
					}

					const bool isMinionModel{ std::strncmp(info.sample, "Minion", 6) == 0 };
					const bool isJungleModel{ std::strncmp(info.sample, "SRU_", 4) == 0 };
					if (!isMinionModel && !isJungleModel) {
						static int skipped{ 0 };
						if (++skipped <= 8) {
							char sk[160]{};
							wsprintfA(sk, "rejected unknown kind=2 sample=%s len=%ld",
								info.sample, static_cast<long>(info.length));
							r3nz_hb::log("list probe: candidate rejected", sk);
						}
						continue;
					}
				}
			}

			char detail[192]{};
			wsprintfA(detail, "kind=%d len=%ld sample=%s slot=0x%I64X obj=0x%I64X",
				info.kind, static_cast<long>(info.length), info.sample,
				static_cast<unsigned long long>(slot),
				static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(candidate)));
			r3nz_hb::log("list probe: candidate", detail);

			switch (info.kind) {
			case 1:
				++heroHits;
				if (info.length > bestHero.length)
					bestHero = info;
				break;
			case 3:
				++turretHits;
				if (info.length > bestTurret.length)
					bestTurret = info;
				break;
			default:
				++minionHits;
				if (info.length > bestMinion.length)
					bestMinion = info;
				break;
			}
		}
	}

	// Install whatever was found. A kind with no candidate is left at 0 so the
	// existing haveHeroes / haveMinions guards keep skipping it -- never point
	// a list at a guess.
	int installed{ 0 };

	const auto install = [&](const list_probe::list_info& info, std::uint64_t& target,
		const char* name) {
		if (!info.object || !info.global_slot)
			return;
		const auto rva{ reinterpret_cast<std::uintptr_t>(info.global_slot)
			- mem.base };
		target = rva;
		++installed;
		char detail[160]{};
		wsprintfA(detail, "%s len=%ld rva=0x%I64X", name,
			static_cast<long>(info.length),
			static_cast<unsigned long long>(rva));
		r3nz_hb::log("list probe: INSTALLED", detail);
	};

	install(bestHero, offsets::global::ManagerTemplate_AIHero_, "HEROLIST");
	install(bestMinion, offsets::global::ManagerTemplate_AIMinionClient_, "MINIONLIST");
	install(bestTurret, offsets::global::ManagerTemplate_AITurret_, "TURRETLIST");

	mem.listProbeFound = installed;

	// Re-read the pointers now that the offsets exist.
	mem.refresh_runtime_pointers();

	char detail[220]{};
	wsprintfA(detail,
		"scanned=%d heroes=%d(%ld) minions=%d(%ld) turrets=%d(%ld) installed=%d",
		scanned,
		heroHits, static_cast<long>(bestHero.length),
		minionHits, static_cast<long>(bestMinion.length),
		turretHits, static_cast<long>(bestTurret.length),
		installed);
	r3nz_hb::log("list probe: DONE", detail);

	// 【2026-12-07】小兵/野怪列表没装上时必须明确告警。
	//
	// 这两个列表是小兵/防御塔/野怪换肤的唯一入口。装不上就意味着那三类换肤
	// 一定不生效 —— 之前这条信息只在 DONE 行的 minions=0(0) 里，很容易被
	// 当成"扫到了但数量为 0"。现在单独打一行，下一轮一看就知道该改哪里。
	//
	// 【2026-12-07 二次修复】判据不能只看 length != 0。
	//
	// 事故：pid=7088 / 3044 装上了 len=8 的列表，首元素是 `SRU_FaeLightWardPad`
	// （守卫眼位底座），于是这条 WARN 保持 False —— 上一轮验证被读成"成功"，
	// 实际 minionList 指向的是场景/特效对象。假安全比直接失败更贵：
	// 它会让人去改根本没错的地方。
	//
	// 现在：装上了但样本名仍属守卫/特效类，同样要 WARN，并把样本名打出来。
	// 真正的小兵模型名一定以 `Minion` 开头（`Minion_BlueMelee` 之类）。
	// 【2026-12-10】降级为普通记录。
	//
	// 小兵 / 野怪 / 防御塔换肤已于 2026-12-07 整体移除（docs/30），
	// 所以"扫不到小兵列表"现在是**预期状态**，不再代表功能缺失。
	// 原来这里打的是 "WARNING ... minion skin will NOT work"，每局都会刷一条，
	// 真机上（pid=6096）它和真正需要关注的告警混在一起，属于噪音。
	// 保留"没有列表"这个事实（排查时仍然有用），但不再用 WARNING 级别措辞。
	if (bestMinion.length == 0) {
		r3nz_hb::log("list probe: no minion/jungle list (expected: minion skin removed, docs/30)");
	} else {
		const bool sampleIsRealMinion{ std::strncmp(bestMinion.sample, "Minion", 6) == 0 };
		const bool sampleIsRealJungle{ std::strncmp(bestMinion.sample, "SRU_", 4) == 0
			&& !list_probe::is_ward_or_effect(bestMinion.sample) };
		if (!sampleIsRealMinion && !sampleIsRealJungle) {
			char d[220]{};
			wsprintfA(d, "sample=%s len=%ld -- installed list is NOT minions/jungle",
				bestMinion.sample, static_cast<long>(bestMinion.length));
			r3nz_hb::log("list probe: WARNING minion list looks wrong", d);
		} else {
			char d[220]{};
			wsprintfA(d, "sample=%s len=%ld kind=%s",
				bestMinion.sample, static_cast<long>(bestMinion.length),
				sampleIsRealMinion ? "minion" : "jungle");
			r3nz_hb::log("list probe: minion list OK", d);		}
	}
	if (bestTurret.length == 0) {
		r3nz_hb::log("list probe: WARNING no turret list installed",
			"turret skin will NOT work");
	}

	// 记录结束时刻（重试门控用），再释放"正在扫描"标志。
	mem.listProbeLastEnd = ::GetTickCount64();
	::InterlockedExchange(&mem.listProbeRunning, 0);
}

// 【2026-12-07 卡顿修复】线程入口。只做一次扫描，然后退出。
static unsigned long __stdcall list_probe_thread(void*) noexcept
{
	run_list_probe_async();
	return 0;
}

// Entry point. Called from the render path when the player is known.
//
// 【2026-12-07 卡顿修复】这个函数现在**只负责发起**，不再自己扫描。
//
// 真机 pid=3044 实测：旧实现在渲染线程同步扫描 97823 个槽位，耗时 3.7 秒，
// 期间画面完全冻结（"非常明显的卡顿"）。扫描必须离开渲染线程。
//
// 返回值语义保持向后兼容：已知结果时返回是否装上了列表；
// 首次（或仍在扫描）返回 false，调用方据此跳过本次下发，但**不会**阻塞。
bool Memory::probe_manager_lists(AIBaseCommon* player) noexcept
{
	if (!player)
		return false;

	if (this->listProbed)
		return this->listProbeFound != 0;

	const auto stackOff{ offsets::AIBaseCommon::CharacterDataStack };
	if (stackOff == 0 || stackOff >= AIBaseCommon::max_field_offset()) {
		r3nz_hb::logv("list probe: skipped, stack offset unusable", "off",
			static_cast<long long>(stackOff));
		// 没有可用 stack 偏移时重扫不可能成功，直接标记完成，避免每帧再试。
		this->listProbed = true;
		return false;
	}

	// 抢占：只有一个线程能真正开始扫描。
	if (::InterlockedCompareExchange(const_cast<long*>(&this->listProbeRunning), 1, 0) != 0)
		return false; // 已在扫描中

	// 【2026-12-07】重试间隔门控。
	//
	// 失败后 listProbed 保持 false 以便重试，但渲染线程是每帧调用的、
	// 每秒上百次 —— 没有门控就会变成"每帧起一个扫描线程"，比原来的
	// 3.7 秒卡顿糟糕得多。
	//
	// 只在"上一次扫描结束之后至少 kProbeRetryMs 毫秒"才允许再次发起。
	// 首次扫描（listProbeAttempts == 0）不受门控。
	if (this->listProbeAttempts > 0) {
		const auto now{ ::GetTickCount64() };
		if (this->listProbeLastEnd != 0
			&& now - this->listProbeLastEnd < kProbeRetryMs) {
			::InterlockedExchange(const_cast<long*>(&this->listProbeRunning), 0);
			return false;
		}
	}

	++this->listProbeAttempts;

	HANDLE h{ ::CreateThread(nullptr, 0, &list_probe_thread, nullptr, 0, nullptr) };
	if (!h) {
		// 线程创建失败：退化为同步执行。会卡一次，但功能不能因此丢掉。
		r3nz_hb::log("list probe: CreateThread failed, falling back to sync scan");
		run_list_probe_async();
		this->listProbed = true;
		return this->listProbeFound != 0;
	}
	::CloseHandle(h);

	return false;
}

// 【2026-12-07】扫描线程完成后由渲染线程调用，把"已完成"状态落定。
//
// 【必须无条件置位】扫描失败（installed == 0）时同样要置 listProbed，
// 否则渲染线程每帧都会看到 !listProbed 并再起一个线程 —— 那是比原来
// 3.7 秒卡顿更糟的持续性开销。
//
// 但"一次就彻底放弃"也有风险：进对局的极早期，player 可能已存在而
// ManagerTemplate 还没建好，此时扫描必然 installed=0。所以失败允许重试，
// 上限 kMaxProbeAttempts 次、每次间隔至少 kProbeRetryMs 毫秒。
void Memory::finish_list_probe() noexcept
{
	// 还有线程在跑：什么都别定，等它结束。
	if (this->listProbeRunning != 0)
		return;

	if (this->listProbed)
		return;

	if (this->listProbeFound > 0) {
		this->listProbed = true;
		return;
	}

	// 失败路径：限次重试。
	if (this->listProbeAttempts >= kMaxProbeAttempts) {
		this->listProbed = true;
		r3nz_hb::logv("list probe: giving up after attempts", "n",
			static_cast<long long>(this->listProbeAttempts));
		return;
	}
}
