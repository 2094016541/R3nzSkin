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

// Entry point. Called once from the render path when the player is known, so
// the CharacterDataStack offset needed to read element models is available.
bool Memory::probe_manager_lists(AIBaseCommon* player) noexcept
{
	if (!player)
		return false;

	if (this->listProbed)
		return this->listProbeFound != 0;

	this->listProbed = true;

	const auto stackOff{ offsets::AIBaseCommon::CharacterDataStack };
	if (stackOff == 0 || stackOff >= 0x4000ull) {
		r3nz_hb::logv("list probe: skipped, stack offset unusable", "off",
			static_cast<long long>(stackOff));
		// Leave listProbed set: retrying without a usable stack offset cannot
		// succeed and would rescan the whole data section every frame.
		return false;
	}

	// 块内 base_skin 位置：探针实测值，未测出时用 SDK 默认 0x18。
	const auto baseSkinOff{ AIBaseCommon::base_skin_offset() };

	list_probe::range ranges[16]{};
	const int rangeCount{ list_probe::data_ranges(ranges, 16) };
	if (rangeCount == 0) {
		r3nz_hb::log("list probe: no writable data sections found");
		return false;
	}

	{
		char detail[128]{};
		wsprintfA(detail, "ranges=%d stackOff=0x%I64X",
			rangeCount, static_cast<unsigned long long>(stackOff));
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
			- this->base };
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

	this->listProbeFound = installed;

	// Re-read the pointers now that the offsets exist.
	this->refresh_runtime_pointers();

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
	// 若这条出现，配合上面的 `candidate rejected sample=...` 就能定位：
	// 是候选列表被判成"未知对象"（前缀不匹配），还是根本没找到候选列表。
	if (bestMinion.length == 0) {
		r3nz_hb::log("list probe: WARNING no minion/jungle list installed",
			"minion skin will NOT work; check rejected sample names above");
	}
	if (bestTurret.length == 0) {
		r3nz_hb::log("list probe: WARNING no turret list installed",
			"turret skin will NOT work");
	}

	return installed > 0;
}
