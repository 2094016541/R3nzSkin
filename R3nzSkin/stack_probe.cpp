// stack_probe.cpp -- locate AIBaseCommon::CharacterDataStack inside the process.
//
// ===========================================================================
// READ THIS BEFORE CHANGING ANYTHING
// ===========================================================================
//
// ## The bug that cost four rounds of real-machine testing
//
// Every earlier version of this file assumed the wrong indirection level.
//
// SIG_PLAYER (the pattern taken from the reference tool's 5-entry CN table at
// image offset 0x197F03) decompiles to:
//
//     48 8B 3D <disp32>   mov  rdi, [rip+disp32]   ; rdi = global player object
//     48 85 FF            test rdi, rdi
//     74 15               je   +0x15
//     48 81 C7 <imm32>    add  rdi, imm32          ; rdi = &player->CharacterDataStack
//
// The real machine reports imm32 = 0x1C0. That `add` computes an address of a
// field **inside** the player object. So CharacterDataStack is stored INLINE at
// player+0x1C0. It is NOT a pointer to somewhere else.
//
// The old probe did:
//
//     cand = *(uintptr_t*)(player + off);          // <- treated an inline field
//     find_model_in_block(cand, 96 bytes)          //    as if it were a pointer
//
// which is one dereference too many. It therefore read whatever happened to live
// at player+off (usually a float matrix, a vtable, a small integer) and then
// scanned 96 bytes at that address looking for a champion name. That is exactly
// why 2081 candidates produced shaped=0 / r2_nullstr=1695: none of them were ever
// pointing at the stack block in the first place.
//
// ## What this version does
//
//   Phase 1  Trust SIG_PLAYER: block = player + imm. Verify it.
//   Phase 2  If that fails, sweep `player + off` for off in [0x08, 0x4000) at
//            8-byte stride, again treating each candidate as an INLINE block.
//   Phase 3  Inside a candidate block, find the AString that holds a champion
//            model name. Accept only when the pointer, the declared length and
//            the declared capacity all agree -- see verify_astring().
//
// A hit yields two independent numbers, and both are needed:
//
//   fieldOffset  how far from `player` the CharacterDataStack block starts
//   strOffset    how far from the block the base_skin AString starts
//
// The old code hard-coded strOffset = 0x18 from the struct layout in
// SDK/CharacterStackData.hpp. If the measurement says 0x18, the struct layout is
// right and the vector / base_skin / gear offsets in the SDK can be trusted. If
// it says something else, only the AString moves and everything downstream must
// be recomputed from it (see base_skin_offset() in SDK/AIBaseCommon.cpp).
//
// ## Safety
//
// Read-only. Nothing is written to game memory. Every read is preceded by a
// VirtualQuery readability check, and the champion-name + length + capacity
// triple gate makes a false positive essentially impossible: a random readable
// address that also spells an exact champion model name, whose neighbouring
// int32 equals that name's length, does not happen by accident.

#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "CheatManager.hpp"
#include "fnv_hash.hpp"
#include "heartbeat.hpp"
#include "memory.hpp"

namespace stack_probe {

	// How far into the player object to look for the CharacterDataStack block.
	//
	// 【2026-12-06 真机实测修正】原来是 0x08..0x4000。真机测出来是 0x35D8，
	// 已经接近 0x4000 的上界——只剩 0x428 的余量。不同英雄/不同对局阶段
	// 对象布局可能略有差异，把上界抬到 0x6000 留足余量，避免"刚好超出范围"
	// 这种最难排查的假阴性。
	//
	// 扫描是 8 字节步长 + VirtualQuery 逐次可读性检查，0x6000 也只有
	// 3072 次迭代，代价可以忽略（真机实测整个探针 0.36 秒）。
	static constexpr std::uint64_t kScanStart{ 0x08 };
	static constexpr std::uint64_t kScanEnd{ 0x6000 };

	// How far inside the block to search for the base_skin AString.
	//
	// 0x100 rather than 0x90: base_skin may sit at 0x18, and CharacterStackData
	// itself spans 0x90 (AString 0x10 + PAD 0x10 + int32 skin + PAD 0x60 +
	// int8 gear + PAD 7), so the whole thing reaches 0xA8. Scanning only 0x90
	// would cut gear off and make derive_ints() silently give up.
	static constexpr std::uint64_t kBlockScanBytes{ 0x100 };

	// A model name is 3..39 chars of [A-Za-z0-9_].
	static constexpr int kMinName{ 3 };
	static constexpr int kMaxName{ 39 };

	struct hit_info {
		bool          found{ false };
		std::uint64_t field_offset{ 0 };   // player + this == CharacterDataStack block
		std::uint64_t str_offset{ 0 };     // block  + this == base_skin.model.str field
		std::uint64_t skin_offset{ 0 };    // AString + this == base_skin.skin (0 = not found)
		bool          model_inline{ false }; // model bytes live in the block, not behind a pointer
		char          model[64]{};
		std::int32_t  skin{ 0 };
		std::int32_t  gear{ 0 };
		std::uintptr_t block{ 0 };
		std::uint64_t declared_len{ 0 };
		std::uint64_t declared_cap{ 0 };
	};

	// ---------------------------------------------------------------------
	// Champion model index
	// ---------------------------------------------------------------------
	//
	// Building this once and scanning a flat array keeps the hot path inside the
	// probe free of std::map lookups (which also keeps the code SEH-friendly if
	// that ever becomes necessary again).

	struct model_index_t {
		std::vector<const char*> names{};
		bool ready{ false };
	};

	static model_index_t& model_index() noexcept
	{
		static model_index_t idx{};
		if (idx.ready)
			return idx;

		idx.ready = true;   // even on failure: never rebuild every call

		if (!cheatManager.database)
			return idx;

		idx.names.reserve(256);
		for (const auto& [hash, vec] : cheatManager.database->champions_skins) {
			(void)hash;
			for (const auto& info : vec) {
				const auto* name{ info.model_name };
				if (!name || !name[0])
					continue;
				// model_name repeats once per skin; keep the list unique so the
				// linear scan stays short.
				bool dup{ false };
				for (const auto* existing : idx.names) {
					if (std::strcmp(existing, name) == 0) { dup = true; break; }
				}
				if (!dup)
					idx.names.push_back(name);
			}
		}

		return idx;
	}

	// Is [p, p+n) committed and readable in this process?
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

	// Is `s` exactly one of the compiled-in champion model names?
	// Character-class and length are pre-checked so the linear scan is cheap.
	static bool is_champion_model(const char* s) noexcept
	{
		if (!s)
			return false;

		int len{ 0 };
		for (; len <= kMaxName; ++len) {
			const char c{ s[len] };
			if (c == 0)
				break;
			const bool ok{ (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
				|| (c >= '0' && c <= '9') || c == '_' };
			if (!ok)
				return false;
		}
		if (len < kMinName || len > kMaxName)
			return false;

		const auto& names{ model_index().names };
		for (const auto* name : names) {
			if (std::strcmp(name, s) == 0)
				return true;
		}
		return false;
	}

	static int name_len(const char* s) noexcept
	{
		int n{ 0 };
		while (n <= kMaxName && s[n])
			++n;
		return n;
	}

	// ---------------------------------------------------------------------
	// AString verification
	// ---------------------------------------------------------------------
	//
	// The game's AString is { const char* str; int32 length; int32 capacity; }
	// (SDK/AString.hpp), 16 bytes total. Locating it by "there is a pointer to a
	// champion name" alone would be weak -- any neighbouring object field could
	// coincidentally hold such a pointer. Requiring length == strlen and
	// capacity in [length, 64] pins it down completely.
	//
	// `field` is the address of the AString itself, i.e. &base_skin.model.
	// On success fills out/len/cap and returns true.

	static bool verify_astring(std::uintptr_t field, char* out, int outSize,
		std::uint64_t* outLen, std::uint64_t* outCap) noexcept
	{
		if (!readable(field, 0x10))
			return false;

		const auto ptr{ *reinterpret_cast<const char* const*>(field) };
		const auto len{ *reinterpret_cast<const std::int32_t*>(field + 8) };
		const auto cap{ *reinterpret_cast<const std::int32_t*>(field + 0xC) };

		if (!ptr || len < kMinName || len > kMaxName)
			return false;
		if (cap < len || cap > 64)
			return false;
		if (!readable(reinterpret_cast<std::uintptr_t>(ptr), static_cast<std::size_t>(len) + 1))
			return false;

		// First byte must be an upper-case letter: every champion model name is
		// capitalised (Ahri, LeeSin, MonkeyKing, ...).
		const char first{ ptr[0] };
		if (first < 'A' || first > 'Z')
			return false;

		if (name_len(ptr) != len)
			return false;
		if (!is_champion_model(ptr))
			return false;

		for (int i{ 0 }; i < len && i < outSize - 1; ++i)
			out[i] = ptr[i];
		out[len < outSize ? len : outSize - 1] = 0;

		*outLen = static_cast<std::uint64_t>(len);
		*outCap = static_cast<std::uint64_t>(cap);
		return true;
	}

	// Same triple gate, but for the case where the model name is stored inline in
	// the block (`char model[N]`) instead of behind a pointer. Kept as a separate
	// path because it changes what get_model_str() must return later.
	static bool verify_inline_model(std::uintptr_t field, char* out, int outSize) noexcept
	{
		if (!readable(field, static_cast<std::size_t>(kMaxName) + 1))
			return false;

		const auto* s{ reinterpret_cast<const char*>(field) };
		const char first{ s[0] };
		if (first < 'A' || first > 'Z')
			return false;
		if (!is_champion_model(s))
			return false;

		int n{ name_len(s) };
		if (n < kMinName || n > kMaxName)
			return false;
		if (n >= outSize)
			n = outSize - 1;
		std::memcpy(out, s, static_cast<std::size_t>(n));
		out[n] = 0;
		return true;
	}

	// ---------------------------------------------------------------------
	// Candidate block verification
	// ---------------------------------------------------------------------
	//
	// `block` is the presumed start of a CharacterDataStack (player + fieldOffset).
	// Walk the first kBlockScanBytes for an AString that holds a champion name.
	//
	// Field order inside the block is deliberately not assumed. Both plausible
	// sub-layouts are accepted:
	//   (a) base_skin.model sits somewhere in the block, AString at that offset
	//   (b) the whole CharacterStackData starts at that offset, so skin/gear can
	//       be derived from it at the SDK's documented spacings
	// and the caller decides from strOffset which one applies.

	static bool locate_in_block(std::uintptr_t block, hit_info& out) noexcept
	{
		if (!readable(block, kBlockScanBytes))
			return false;

		// Prefer the widest-scan-excluded offsets first: base_skin in the
		// documented layout starts at 0x18, and 0x18 is by far the most likely
		// answer, so trying the cheap case first keeps the common path short.
		static constexpr std::uint64_t kPreferred[]{
			0x18, 0x00, 0x20, 0x10, 0x28, 0x30, 0x38, 0x40, 0x48, 0x50,
			0x58, 0x60, 0x68, 0x70, 0x78, 0x80, 0x88, 0x08
		};

		for (const auto strOff : kPreferred) {
			if (strOff + 0x10 > kBlockScanBytes)
				continue;

			char model[64]{};
			std::uint64_t len{ 0 }, cap{ 0 };
			if (verify_astring(block + strOff, model, sizeof(model), &len, &cap)) {
				out.found = true;
				out.str_offset = strOff;
				out.model_inline = false;
				std::memcpy(out.model, model, sizeof(out.model));
				out.declared_len = len;
				out.declared_cap = cap;
				return true;
			}

			// Fallback: inline character array.
			char inline_model[64]{};
			if (verify_inline_model(block + strOff, inline_model, sizeof(inline_model))) {
				out.found = true;
				out.str_offset = strOff;
				out.model_inline = true;
				std::memcpy(out.model, inline_model, sizeof(out.model));
				out.declared_len = static_cast<std::uint64_t>(name_len(inline_model));
				out.declared_cap = out.declared_len;
				return true;
			}
		}

		return false;
	}

	// Derive skin / gear from the measured AString position.
	//
	// ===================================================================
	// 【2026-12-06 20:04 真机日志：上一版的"搜索"策略已回退】
	//
	// 上一版在 AString 之后搜 [0,200] 的 int32，真机搜出 0x14 并被写进
	// skin 字段，结果写坏相邻内存，1 毫秒后 GUI 渲染 0xC0000005、
	// 随后热键路径同样 0xC0000005。
	//
	// 结论：**在未知布局里按数值范围搜索字段位置是不可行的**。
	// 块内到处都有小整数，命中率极高而正确率极低，且错误的写入不会立刻报错，
	// 只会让游戏在几百毫秒后崩 —— 这是最坏的一类缺陷。
	//
	// 现在只报告，不猜：
	//   · strOff == 0x18（SDK 布局成立）-> 按声明的 +0x20 / +0x84 读
	//   · 否则 skin/gear 一律置 -1，只用于日志展示
	// 真正的偏移必须从指令层面取证（见文档 21）。
	// ===================================================================
	static void derive_ints(std::uintptr_t block, const hit_info& hit,
		std::int32_t& skin, std::int32_t& gear) noexcept
	{
		skin = -1;
		gear = -1;

		if (hit.model_inline)
			return;
		if (hit.str_offset != 0x18)
			return;              // 布局与 SDK 不同，不做任何猜测

		__try {
			const auto base{ block + hit.str_offset };
			if (!readable(base + 0x20, 4))
				return;
			const auto s{ *reinterpret_cast<const std::int32_t*>(base + 0x20) };
			if (s < 0 || s > 200)
				return;
			skin = s;

			if (readable(base + 0x84, 1)) {
				const auto g{ *reinterpret_cast<const std::int8_t*>(base + 0x84) };
				if (g >= -1 && g <= 15)
					gear = g;
			}
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			skin = -1;
			gear = -1;
		}
	}

	// skin 字段相对 **AString 起点** 的偏移。
	//
	// ===================================================================
	// 【2026-12-06 20:04 真机日志：本函数上一版是错的，已回退】
	//
	// 上一版在 AString 之后 [0x10, 0x180) 里搜索"第一个落在 [0,200] 的 int32"，
	// 真机搜出 skinOff=0x14 并写入了 skin=1。紧接着：
	//
	//   20:04:42.697  change_skin: writing base_skin.skin  skinOff=0x14 skin=1
	//   20:04:42.698  GUI menu build SEH caught  (1ms 后)
	//   20:04:57.517  keydown SEH caught  code=0xC0000005
	//
	// 0x14 不是 skin 字段。AString 自身占 0x00..0x0F（str 8B + len 4B + cap 4B），
	// 0x10 之后是块内的其他数据，那里恰好有个小整数。把 1 写进去破坏了相邻结构，
	// 于是 GUI 渲染与热键路径双双访问冲突。
	//
	// 教训：在未知布局里"搜索一个数值范围"会命中无关数据，而写入错误的 4 字节
	// 比不写危险得多 —— 它不会报错，只会让游戏在几百毫秒后崩。所以这里回退为
	// **必须由 layout_verified() 放行**，否则返回 0，set_skin() 拒绝写入。
	//
	// 要让国服真正能换肤，需要的是**从指令层面**确定 skin 字段的偏移
	// （与 SIG_PLAYER 那条 add 同源的证据），而不是扫描数值范围。见文档 21。
	// ===================================================================
	static std::uint64_t find_skin_offset(std::uintptr_t block, std::uint64_t strOff) noexcept
	{
		// 只有 SDK 布局成立（strOff == 0x18）时，skin 在 AString 之后 0x20
		// 才是有依据的 —— 那是 SDK/CharacterStackData.hpp 声明的排布。
		// 实测 strOff=0x88 时整块布局与 SDK 不同，0x20 这个间距同样没有依据，
		// 因此不提供任何猜测值。
		if (strOff != 0x18)
			return 0;

		(void)block;
		return 0x20;
	}

	// Scan the player object for an INLINE CharacterDataStack block that holds a
	// real champion model name.
	static hit_info locate(void* playerRaw) noexcept
	{
		hit_info best{};
		if (!playerRaw)
			return best;

		const auto player{ reinterpret_cast<std::uintptr_t>(playerRaw) };

		// ---- Phase 1: trust SIG_PLAYER's imm32 -----------------------------
		//
		// The instruction `add rdi, imm32` at the SIG_PLAYER site is the game
		// computing &player->CharacterDataStack itself. Try that offset first:
		// when it verifies, we are done in a handful of reads.
		{
			const auto sigOff{ offsets::AIBaseCommon::CharacterDataStack };
			if (sigOff >= kScanStart && sigOff < kScanEnd) {
				hit_info h{};
				const auto block{ player + static_cast<std::uintptr_t>(sigOff) };
				if (locate_in_block(block, h)) {
					h.field_offset = sigOff;
					h.block = block;
					derive_ints(block, h, h.skin, h.gear);
					h.skin_offset = find_skin_offset(block, h.str_offset);
					r3nz_hb::log("stack probe: verified SIG_PLAYER offset", "phase=1");
					return h;
				}
			}
		}

		// ---- Phase 2: sweep, treating every candidate as INLINE ------------
		bool anyReadable{ false };
		for (std::uint64_t off{ kScanStart }; off < kScanEnd; off += 8) {
			const auto block{ player + static_cast<std::uintptr_t>(off) };
			if (!readable(block, 0x10))
				break;                    // past the end of the readable region
			anyReadable = true;

			hit_info h{};
			if (!locate_in_block(block, h))
				continue;

			h.field_offset = off;
			h.block = block;
			derive_ints(block, h, h.skin, h.gear);
			h.skin_offset = find_skin_offset(block, h.str_offset);
			return h;
		}

		if (!anyReadable) {
			// player itself is not a readable object -- the pointer is stale or
			// points at something that has since been released.
			r3nz_hb::log("stack probe: WARNING", "player object not readable");
		}
		return best;
	}

	// -------------------------------------------------------------------
	// 【2026-12-06 新增】把块内容按 8 字节一行导出到心跳日志。
	//
	// 为什么必须有它：真机测出 fieldOff=0x35D8 / strOff=0x88 之后，我连续两轮
	// 都只能**猜** skin 在什么位置（先猜 +0x20，再猜"搜索 [0,200]"），
	// 第二次猜错还把内存写坏导致 0xC0000005。这是典型的"用猜测代替证据"。
	//
	// 现在把块的前 0x200 字节原样打出来。有了它就能直接看出：
	//   · 0x88 处确实是 AString（3 个字段：指针 / 长度 / 容量）
	//   · 0x88 之前和之后各是什么（vector 的 begin/end/cap？还是别的）
	//   · 哪个 int32 是 skin、哪个 int8 是 gear
	// 一次导出胜过十次推断。
	//
	// 只打一次（FOUND 时），不影响性能。每行 4 个 qword，共 0x200/8/4 = 16 行。
	// -------------------------------------------------------------------
	static void dump_block(std::uintptr_t block, std::uint64_t strOff) noexcept
	{
		constexpr std::uint64_t kBytes{ 0x200 };
		if (!readable(block, kBytes))
			return;

		{
			char head[128]{};
			wsprintfA(head, "block=0x%I64X strOff=0x%I64X (row = 32 bytes)",
				static_cast<unsigned long long>(block),
				static_cast<unsigned long long>(strOff));
			r3nz_hb::log("stack probe: BLOCK DUMP", head);
		}

		__try {
			for (std::uint64_t row{ 0 }; row < kBytes; row += 0x20) {
				char line[160]{};
				int n{ 0 };

				// 偏移前缀
				n += wsprintfA(line + n, "+%03I64X |", static_cast<unsigned long long>(row));

				// 4 个 qword
				for (int i{ 0 }; i < 4; ++i) {
					const auto v{ *reinterpret_cast<const std::uint64_t*>(block + row + i * 8) };
					n += wsprintfA(line + n, " %016I64X", static_cast<unsigned long long>(v));
				}

				// 若这一行覆盖了 strOff，标出来，便于对照
				if (strOff >= row && strOff < row + 0x20)
					wsprintfA(line + n, "  <- strOff");

				r3nz_hb::log("stack probe: BLOCK DUMP", line);
			}
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			r3nz_hb::log("stack probe: BLOCK DUMP aborted (SEH)");
		}
	}

} // namespace stack_probe

// ---------------------------------------------------------------------------
// 【2026-12-06 新增】实证校验某个候选偏移是否真的是 CharacterDataStack。
//
// 只做一件事：拿当前玩家对象，试读 player+cand，看块内是否存在一个
// 长度自洽且命中皮肤表的英雄模型名。判据与探针完全一致，因此不会出现
// "探针认为 A 对、这里认为 B 对"的分歧。
//
// 调用方是 Memory::recover_stack_offset_from_player_sig()。它原本无条件
// 安装 SIG_PLAYER 的 imm32，真机上把探针实测的 0x35D8 覆盖成了 0x1C0。
// 有了这道闸门，那个值必须先证明自己。
//
// 放在 stack_probe.cpp 而不是 memory.cpp：判定逻辑（readable /
// verify_astring / is_champion_model / locate_in_block）全都定义在这里，
// 跨文件调用它们需要把实现细节暴露到头文件，得不偿失。
// ---------------------------------------------------------------------------
bool Memory::verify_offset_by_model(std::uint64_t cand) const noexcept
{
	if (cand == 0 || cand >= AIBaseCommon::max_field_offset())
		return false;

	// 取一个玩家对象：优先用已解析的，否则重读槽位。
	std::uintptr_t player{ reinterpret_cast<std::uintptr_t>(this->localPlayer) };
	if (player == 0) {
		__try {
			const auto off{ offsets::global::Player };
			if (off != 0 && off < 0x10000000ull && this->base != 0)
				player = *reinterpret_cast<const std::uintptr_t*>(this->base + off);
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			player = 0;
		}
	}
	if (player == 0)
		return false;

	const auto block{ player + static_cast<std::uintptr_t>(cand) };
	stack_probe::hit_info h{};
	if (!stack_probe::locate_in_block(block, h))
		return false;

	// 命中即可，但把结论打进日志，便于与探针的结果对照。
	char detail[200]{};
	wsprintfA(detail, "cand=0x%I64X strOff=0x%I64X model=%s player=0x%I64X",
		static_cast<unsigned long long>(cand),
		static_cast<unsigned long long>(h.str_offset),
		h.model,
		static_cast<unsigned long long>(player));
	r3nz_hb::log("offset verify: champion model found", detail);
	return true;
}

// ---------------------------------------------------------------------------
// Entry point. Called from the render path as soon as a player pointer exists.
// ---------------------------------------------------------------------------
bool Memory::probe_character_data_stack(AIBaseCommon* player) noexcept
{
	if (!player)
		return false;

	// 【2026-12-06】"已完成"的判据要三个偏移都拿到。
	//
	// 原来只看 stackOffsetProbe != 0。但换肤真正需要的是 field + baseSkin +
	// skin 三个值：field 决定块在哪，baseSkin 决定 model 在哪，skin 决定往哪写。
	// 只测到 field 就提前返回，会让 skin 偏移永远为 0，set_skin() 因此拒绝写入，
	// 表现就是"探针 FOUND 了但换肤还是不生效"。
	if (this->stackOffsetProbed && this->stackOffsetProbe != 0
		&& this->baseSkinOffsetProbe != 0
		&& offsets::AIBaseCommon::CharacterDataStack_Skin != 0)
		return true;

	// Do not latch on failure: the player object is only fully built once the
	// match starts, so an early attempt can legitimately find nothing. Retry at
	// a bounded rate instead of rescanning every frame.
	{
		static ::DWORD lastAttempt{ 0 };
		const auto now{ ::GetTickCount() };
		if (lastAttempt != 0 && (now - lastAttempt) < 2000)
			return false;
		lastAttempt = now;
	}

	const auto playerAddr{ reinterpret_cast<std::uintptr_t>(player) };

	{
		char detail[128]{};
		wsprintfA(detail, "player=0x%I64X sigImm=0x%I64X",
			static_cast<unsigned long long>(playerAddr),
			static_cast<unsigned long long>(offsets::AIBaseCommon::CharacterDataStack));
		r3nz_hb::log("stack probe: SCAN BEGIN", detail);
	}

	const auto h{ stack_probe::locate(player) };

	if (!h.found) {
		// 【兜底】直接扫玩家对象失败时，重新从 SIG_PLAYER 槽位读一次玩家指针再扫。
		//
		// 为什么需要：localPlayer 是 Search 阶段读的槽位快照，而槽位内容会随
		// 对局阶段变化（选人 -> 加载 -> 进对局）。早期快照可能指向一个已经
		// 失效或不是英雄的对象（真机日志里 player=0x93B24020 的 RAW DUMP
		// 全是浮点矩阵数据，正符合这一点）。
		std::uintptr_t fresh{ 0 };
		__try {
			const auto off{ offsets::global::Player };
			if (off != 0 && off < 0x10000000ull && this->base != 0) {
				fresh = *reinterpret_cast<const std::uintptr_t*>(this->base + off);
			}
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			fresh = 0;
		}

		if (fresh != 0 && fresh != playerAddr) {
			char detail[128]{};
			wsprintfA(detail, "stale=0x%I64X fresh=0x%I64X",
				static_cast<unsigned long long>(playerAddr),
				static_cast<unsigned long long>(fresh));
			r3nz_hb::log("stack probe: retrying with refreshed player", detail);

			const auto h2{ stack_probe::locate(reinterpret_cast<void*>(fresh)) };
			if (h2.found) {
				offsets::AIBaseCommon::CharacterDataStack = h2.field_offset;
				offsets::AIBaseCommon::CharacterDataStack_BaseSkin = h2.str_offset;
				if (h2.skin_offset != 0)
					offsets::AIBaseCommon::CharacterDataStack_Skin = h2.skin_offset;
				this->stackOffsetProbe = h2.field_offset;
				this->baseSkinOffsetProbe = h2.str_offset;
				this->stackOffsetProbed = true;

				char ok[240]{};
				wsprintfA(ok,
					"fieldOff=0x%I64X strOff=0x%I64X block=0x%I64X model=%s skin=%ld gear=%ld inline=%d (refreshed player)",
					static_cast<unsigned long long>(h2.field_offset),
					static_cast<unsigned long long>(h2.str_offset),
					static_cast<unsigned long long>(h2.block),
					h2.model, static_cast<long>(h2.skin), static_cast<long>(h2.gear),
					h2.model_inline ? 1 : 0);
				r3nz_hb::log("stack probe: FOUND", ok);
				return true;
			}
		}

		static int failures{ 0 };
		if (++failures <= 5 || (failures % 30) == 0) {
			char detail[96]{};
			wsprintfA(detail, "n=%d range=0x%I64X-0x%I64X",
				failures,
				static_cast<unsigned long long>(stack_probe::kScanStart),
				static_cast<unsigned long long>(stack_probe::kScanEnd));
			r3nz_hb::log("stack probe: no champion model found near player", detail);
		}
		return false;
	}

	// Install both measured offsets. field_offset is the only value change_skin
	// needs to find the block; str_offset lets every AString / skin / gear access
	// be derived without trusting the struct layout.
	offsets::AIBaseCommon::CharacterDataStack = h.field_offset;
	offsets::AIBaseCommon::CharacterDataStack_BaseSkin = h.str_offset;
	if (h.skin_offset != 0)
		offsets::AIBaseCommon::CharacterDataStack_Skin = h.skin_offset;
	this->stackOffsetProbe = h.field_offset;
	this->baseSkinOffsetProbe = h.str_offset;
	this->stackOffsetProbed = true;

	// 导出块内容。这是"从猜测转为证据"的关键一步：
	// 下一轮真机日志里就能直接看到 0x88 前后各字段的真实含义，
	// 不需要再靠 reason 码和数值范围去反推。
	stack_probe::dump_block(h.block, h.str_offset);

	{
		char detail[260]{};
		wsprintfA(detail,
			"fieldOff=0x%I64X strOff=0x%I64X skinOff=0x%I64X block=0x%I64X model=%s skin=%ld gear=%ld inline=%d len=%ld cap=%ld",
			static_cast<unsigned long long>(h.field_offset),
			static_cast<unsigned long long>(h.str_offset),
			static_cast<unsigned long long>(h.skin_offset),
			static_cast<unsigned long long>(h.block),
			h.model, static_cast<long>(h.skin), static_cast<long>(h.gear),
			h.model_inline ? 1 : 0,
			static_cast<long>(h.declared_len), static_cast<long>(h.declared_cap));
		r3nz_hb::log("stack probe: FOUND", detail);
	}

	// If the model sits somewhere other than the assumed +0x18 inside the block,
	// record it: the AString accessor in SDK/CharacterDataStack.hpp uses the
	// struct layout, so a mismatch here must be visible.
	if (h.str_offset != 0x18) {
		char detail[160]{};
		wsprintfA(detail, "strOff=0x%I64X (assumed 0x18) -- layout differs, deriving from AString",
			static_cast<unsigned long long>(h.str_offset));
		r3nz_hb::log("stack probe: WARNING", detail);
	}

	return true;
}
