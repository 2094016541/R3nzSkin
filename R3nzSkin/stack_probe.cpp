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
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "CheatManager.hpp"
#include "encryption.hpp"
#include "fnv_hash.hpp"
#include "heartbeat.hpp"
#include "memory.hpp"

namespace stack_probe {

	// -------------------------------------------------------------------
	// 【2026-12-06 20:30 真机 BLOCK DUMP 定论的偏移】
	//
	// 这两个值是本轮唯一可靠的结论，来源是完整的十六进制 dump，
	// 不是推理。见 verify_stack_layout() 上方注释里的逐字段核对。
	// -------------------------------------------------------------------
	static constexpr std::uint64_t kKnownStackOffset{ 0x3648 };  // player -> CharacterDataStack
	static constexpr std::uint64_t kStrOffsetInBlock{ 0x18 };    // block  -> base_skin.model (AString)

	// How far into the player object to look for the CharacterDataStack block.
	//
	// 【2026-12-08 适配修正】kScanEnd 必须与 AIBaseCommon::max_field_offset()
	// 保持一致，否则会出现"探到了却被判死"的静默失败：
	//
	//   本文件扫描到 0x6000，而 verify_offset_by_model / stack_offset_usable()
	//   用的是 0x4000。假如新版客户端把字段挪到 0x4000..0x6000 之间，
	//   Phase 3 会成功 locate 出这个偏移，随后每一条校验却因为
	//   `off >= kMaxFieldOffset` 而拒绝它 —— 日志上表现为
	//   "stack probe: FOUND" 之后换肤依旧不生效，且没有任何报错指向真正原因。
	//
	// 现在统一由 max_field_offset() 决定：扫描窗口不超过它，两处不会漂移。
	// 上限放在 16 KiB 的理由见 AIBaseCommon.hpp 的注释（对象字段不会更大）。
	static constexpr std::uint64_t kScanStart{ 0x08 };
	static constexpr std::uint64_t kScanEnd{ AIBaseCommon::max_field_offset() };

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

	// 【2026-12-08 新增】上一次扫描的失败分类计数。
	//
	// 目的只有一个：让"探针全灭"这件事可归因。适配新版本时，只知道
	// "没找到"等于什么都不知道 —— 必须区分是 player 指针失效、
	// 还是结构变了、还是窗口没扫完。
	struct failure_stats {
		std::int32_t readable_slots{ 0 };    // 扫到可读槽位数
		std::int32_t shaped{ 0 };            // 通过 verify_stack_layout 的候选数
		std::int32_t vec_bad{ 0 };           // 卡在 vector 三指针
		std::int32_t astring_bad{ 0 };       // 卡在 AString / 模型名
		bool         range_exhausted{ false }; // 提前撞到不可读页
		// 【2026-12-10 新增】是否真的扫到了窗口末尾。
		// true = 上限可能不够（字段被挪到 kScanEnd 之后）；
		// false = 提前撞到不可读页，对象比窗口小，属正常。
		// 这两个情况的修法完全不同，必须能区分。
		bool         scanned_full{ false };
	};
	inline failure_stats last_failure{};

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

	// -------------------------------------------------------------------
	// 【2026-12-06 新增】结构自洽校验：判定 `block` 是否真的是
	// CharacterDataStack 的起点。
	//
	// 为什么必须换掉旧办法：旧 locate_in_block 只在一张固定的候选表
	// （0x18, 0x00, 0x20, …, 0x88, 0x08）里试，命中即返回。由于扫描自低向高，
	// 而 AString 的绝对地址是固定的，凡是 `B + k = AString`（k 在表内）的 B
	// 都能通过 —— 于是取到的是**最小的**那个 B，也就是 k 最大的那个候选。
	// 0x35D8/strOff=0x88 就是这样来的：它是"候选表里最大项 0x88"的产物，
	// 而不是布局的实测值。真机 dump 证明真实起点在 AString-0x18。
	//
	// 新的判据不靠候选表，而是要求 SDK 声明的**整块结构同时成立**：
	//   block+0x00  std::vector  begin/end/cap
	//               -> 三者为 0（空）或 begin<=end<=cap 且都在可读堆上
	//   block+0x18  base_skin.model AString -> str 可读且命中英雄名，len/cap 自洽
	//   block+0x38  base_skin.skin  int32   -> 在 [0, 200]
	//   block+0x9C  base_skin.gear  int8    -> 在 [-1, 15]
	//
	// 四者同时成立才算命中。这套约束在真机 dump 上逐项通过（见上方注释），
	// 而在错误基址上不可能同时成立 —— 这就消除了"自洽但不唯一"的歧义。
	// -------------------------------------------------------------------
	// 【2026-12-08】失败原因出参。nullptr 表示调用方不关心（Phase 1/2 就是如此）。
	enum class reject_reason { none, unreadable, vec, astring, skin, gear };

	static bool verify_stack_layout(std::uintptr_t block, char* modelOut,
		int modelOutSize, std::uint64_t* lenOut, std::uint64_t* capOut,
		reject_reason* whyOut = nullptr) noexcept
	{
		const auto fail = [whyOut](reject_reason r) noexcept -> bool {
			if (whyOut) *whyOut = r;
			return false;
		};
		// SDK/CharacterStackData.hpp 的声明间距（相对块起始）：
		//   base_skin 在 +0x18（std::vector 占 0x18）
		//   块内偏移    字段
		//   +0x18       base_skin.model.str / len / cap   (AString, 0x10)
		//   +0x38       base_skin.skin                    (int32)
		//   +0x9C       base_skin.gear                    (int8)
		constexpr std::uint64_t kBaseSkin{ 0x18 };
		constexpr std::uint64_t kSkinOff{ kBaseSkin + 0x20 };   // 0x38
		constexpr std::uint64_t kGearOff{ kBaseSkin + 0x84 };   // 0x9C
		constexpr std::uint64_t kBlockBytes{ kGearOff + 1 };

		if (!readable(block, kBlockBytes))
			return fail(reject_reason::unreadable);

		__try {
			// ---- 1) vector 三指针 ----
			const auto vecBegin{ *reinterpret_cast<const std::uintptr_t*>(block + 0x00) };
			const auto vecEnd{ *reinterpret_cast<const std::uintptr_t*>(block + 0x08) };
			const auto vecCap{ *reinterpret_cast<const std::uintptr_t*>(block + 0x10) };

			if (vecBegin == 0 && vecEnd == 0 && vecCap == 0) {
				// 空 vector：合法。真机 dump 就是这种状态。
			} else {
				// 非空时三者必须递增且指向可读堆。
				if (!(vecBegin <= vecEnd && vecEnd <= vecCap))
					return fail(reject_reason::vec);
				if (vecBegin != 0 && !readable(vecBegin, 0x10))
					return fail(reject_reason::vec);
				if (vecBegin > 0x00007FFFFFFFFFFFull)
					return fail(reject_reason::vec);
			}

			// ---- 2) base_skin.model 这个 AString ----
			char model[64]{};
			std::uint64_t len{ 0 }, cap{ 0 };
			if (!verify_astring(block + kBaseSkin, model, sizeof(model), &len, &cap))
				return fail(reject_reason::astring);

			// ---- 3) skin ----
			const auto skin{ *reinterpret_cast<const std::int32_t*>(block + kSkinOff) };
			if (skin < 0 || skin > 200)
				return fail(reject_reason::skin);

			// ---- 4) gear ----
			const auto gear{ *reinterpret_cast<const std::int8_t*>(block + kGearOff) };
			if (gear < -1 || gear > 15)
				return fail(reject_reason::gear);

			if (modelOut && modelOutSize > 0) {
				std::memcpy(modelOut, model, sizeof(model));
				modelOut[modelOutSize - 1] = 0;
			}
			if (lenOut) *lenOut = len;
			if (capOut) *capOut = cap;
			if (whyOut) *whyOut = reject_reason::none;
			return true;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			return fail(reject_reason::unreadable);
		}
	}

	static hit_info locate(void* playerRaw) noexcept
	{
		hit_info best{};
		if (!playerRaw)
			return best;

		const auto player{ reinterpret_cast<std::uintptr_t>(playerRaw) };

		// ---- Phase 1: 优先试用"已知正确"的偏移 ----
		//
		// 0x3648 由 2026-12-06 20:30 的真机 BLOCK DUMP 定论得出，并逐字段核对：
		// vector 三指针全 0、AString=Jinx(4/5)、skin=0、gear=-1。
		// 先试它，命中就只读几十字节，不必扫全窗口。
		{
			hit_info h{};
			const auto block{ player + kKnownStackOffset };
			if (verify_stack_layout(block, h.model, sizeof(h.model), &h.declared_len, &h.declared_cap)) {
				h.found = true;
				h.field_offset = kKnownStackOffset;
				h.str_offset = kStrOffsetInBlock;
				h.block = block;
				h.model_inline = false;
				h.skin = 0;
				h.gear = 0;
				// 读回当前 skin / gear 供日志对照
				if (readable(block + kStrOffsetInBlock + 0x20, 4)) {
					const auto s{ *reinterpret_cast<const std::int32_t*>(block + kStrOffsetInBlock + 0x20) };
					if (s >= 0 && s <= 200) h.skin = s;
				}
				if (readable(block + kStrOffsetInBlock + 0x84, 1)) {
					const auto g{ *reinterpret_cast<const std::int8_t*>(block + kStrOffsetInBlock + 0x84) };
					if (g >= -1 && g <= 15) h.gear = g;
				}
				// skin 字段相对 AString 起点的偏移 = 0x20（SDK 声明，已由 dump 核对）
				h.skin_offset = 0x20;
				r3nz_hb::log("stack probe: verified known offset 0x3648 (SDK layout confirmed)", "phase=1");
				return h;
			}
		}

		// ---- Phase 2: 其余已知候选（旧偏移，兼容性）----
		{
			const auto sigOff{ offsets::AIBaseCommon::CharacterDataStack };
			if (sigOff != kKnownStackOffset && sigOff >= kScanStart && sigOff < kScanEnd) {
				hit_info h{};
				const auto block{ player + static_cast<std::uintptr_t>(sigOff) };
				if (verify_stack_layout(block, h.model, sizeof(h.model), &h.declared_len, &h.declared_cap)) {
					h.found = true;
					h.field_offset = sigOff;
					h.str_offset = kStrOffsetInBlock;
					h.block = block;
					h.model_inline = false;
					h.skin_offset = 0x20;
					r3nz_hb::log("stack probe: verified prior offset", "phase=2");
					return h;
				}
			}
		}

		// ---- Phase 3: 全窗口扫描，用结构自洽校验 ----
		//
		// 【2026-12-08】扫描同时记录失败分类，供上层归因（见 failure_stats）。
		// 这些计数只在失败时有意义，成功路径不读它们，所以不影响性能。
		last_failure = failure_stats{};
		bool anyReadable{ false };
		// 【2026-12-10】记录扫描实际走到了哪里，用来区分三种收尾方式：
		//   lastOff 接近 kScanEnd  -> 正常扫满整个窗口，候选都不匹配（布局变了）
		//   lastOff 远小于 kScanEnd -> 撞到不可读页提前退出（对象比窗口小，正常）
		//   lastOff 为 0            -> 第一个偏移就不可读（player 指针有问题）
		std::uint64_t lastOff{ 0 };
		for (std::uint64_t off{ kScanStart }; off < kScanEnd; off += 8) {
			lastOff = off;
			const auto block{ player + static_cast<std::uintptr_t>(off) };
			if (!readable(block, 0x10)) {
				// 撞到不可读页：记录是"提前结束"还是"正常扫完"。
				// 若在窗口远未结束时就 break，说明对象实际尺寸比窗口小，
				// 这是正常现象；但若在很小偏移就 break，说明 player 本身有问题。
				last_failure.range_exhausted = true;
				break;                    // past the end of the readable region
			}
			anyReadable = true;
			++last_failure.readable_slots;

			hit_info h{};
			reject_reason why{ reject_reason::none };
			if (!verify_stack_layout(block, h.model, sizeof(h.model), &h.declared_len, &h.declared_cap, &why)) {
				// 按失败点分类计数：适配新版本时靠这几个数就能判断
				// "是布局变了" 还是 "player 指针不对"。
				switch (why) {
				case reject_reason::vec:     ++last_failure.vec_bad; break;
				case reject_reason::astring: ++last_failure.astring_bad; break;
				case reject_reason::skin:
				case reject_reason::gear:    ++last_failure.astring_bad; break;  // 已过 AString，归入"结构相近"
				default: break;
				}
				continue;
			}

			h.found = true;
			h.field_offset = off;
			h.str_offset = kStrOffsetInBlock;
			h.block = block;
			h.model_inline = false;
			h.skin_offset = 0x20;
			last_failure.shaped = 1;
			r3nz_hb::log("stack probe: verified by layout scan", "phase=3");
			return h;
		}

		if (!anyReadable) {
			// player itself is not a readable object -- the pointer is stale or
			// points at something that has since been released.
			r3nz_hb::log("stack probe: WARNING", "player object not readable");
		}

		// 【2026-12-10】把"扫到哪、算不算扫满"记下来。
		//
		// 这条日志解决的是一个具体的排查盲区：如果新版本把字段挪到了
		// kScanEnd 之外，Phase 3 会正常结束、候选全不匹配，日志只说
		// "no champion model found"，看起来跟"布局变了"一模一样，
		// 但两者的修法完全不同（一个是调上限，一个是按新 dump 改偏移）。
		//
		// scanned_full=1 表示扫到了窗口末尾仍无命中 —— 上限可能不够；
		// scanned_full=0 表示提前撞到不可读页 —— 对象比窗口小，属正常。
		{
			const bool scannedFull{ lastOff + 8 >= kScanEnd };
			last_failure.scanned_full = scannedFull;
			char detail[128]{};
			wsprintfA(detail, "lastOff=0x%I64X scanEnd=0x%I64X scanned_full=%ld",
				static_cast<unsigned long long>(lastOff),
				static_cast<unsigned long long>(kScanEnd),
				scannedFull ? 1L : 0L);
			r3nz_hb::log("stack probe: scan range", detail);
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
	// 【2026-12-06】改用结构自洽校验，不再用"候选表 + 第一个命中"的旧判据。
	// 旧判据会把 0x35D8 这种伪影判为有效 —— 它只是候选表最大项 0x88 的产物。
	char model[64]{};
	std::uint64_t len{ 0 }, cap{ 0 };
	if (!stack_probe::verify_stack_layout(block, model, sizeof(model), &len, &cap))
		return false;

	// 命中即可，但把结论打进日志，便于与探针的结果对照。
	char detail[200]{};
	wsprintfA(detail, "cand=0x%I64X model=%s len=%ld cap=%ld player=0x%I64X",
		static_cast<unsigned long long>(cand),
		model,
		static_cast<long>(len), static_cast<long>(cap),
		static_cast<unsigned long long>(player));
	r3nz_hb::log("offset verify: stack layout confirmed", detail);
	return true;
}

// ---------------------------------------------------------------------------
// Entry point. Called from the render path as soon as a player pointer exists.
// ---------------------------------------------------------------------------
bool Memory::probe_character_data_stack(AIBaseCommon* player) noexcept
{
	if (!player)
		return false;

	// 【2026-12-06】"已完成"的判据：**拿到 field 与 str 偏移即可**，不再要求
	// skin 偏移非零。
	//
	// 上一版要求三个偏移都非零才算完成，但 find_skin_offset() 在 strOff != 0x18
	// 时返回 0 —— 真机 strOff 恰好是 0x88 之外的值时它就永远是 0，于是探针
	// 每 2 秒重扫一次重导一次。20:30 那一局因此产生 453 行重复的 BLOCK DUMP、
	// 日志从 73 KB 涨到 597 KB。这属于自己制造的噪声，会淹掉真正的证据。
	//
	// 现在：layout_verified()（strOff==0x18）时 skin 偏移一定可用；否则本来
	// 也不允许直接写 skin，探针重跑没有意义。所以判据只看前两项。
	if (this->stackOffsetProbed && this->stackOffsetProbe != 0
		&& this->baseSkinOffsetProbe != 0)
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

		// 【2026-12-08 适配改进】失败也要可归因。
		//
		// 旧日志（pid=17828，21:14-21:31 整局）只有 21 条一模一样的
		// "no champion model found"，看不到：扫了多大范围、player 是否可读、
		// SIG_PLAYER 槽位当时是什么、是不是压根没扫到可读区域。
		// 适配新版本时这等于没有证据，只能盲猜。
		//
		// 现在把 last_failure 里的分类计数一并写出，一次就能区分：
		//   readable=0            -> player 指针失效（槽位快照过期）
		//   readable>0 且 shaped=0 -> 扫到了内存但结构全不符（布局变了）
		//   vec_bad>0              -> 有候选卡在 vector 三指针这一关
		//   astring_bad>0          -> 有候选卡在 AString（模型名）这一关
		//   exhausted=1            -> 提前撞到不可读页，窗口没扫完
		//   scanned_full=1         -> 扫到窗口末尾仍无命中，**上限可能不够**（2026-12-10）
		//
		// scanned_full 是这一版新增的关键判据：它把"布局变了"和"字段被挪到
		// 扫描上限之外"分开。前者要按新 dump 改偏移，后者只要调大
		// AIBaseCommon::max_field_offset()。没有这个标志时两种情况长得一模一样。
		{
			static int failures{ 0 };
			if (++failures <= 5 || (failures % 30) == 0) {
				char detail[256]{};
				wsprintfA(detail,
					"n=%d range=0x%I64X-0x%I64X player=0x%I64X readable=%ld shaped=%ld vec_bad=%ld astring_bad=%ld exhausted=%ld scanned_full=%ld",
					failures,
					static_cast<unsigned long long>(stack_probe::kScanStart),
					static_cast<unsigned long long>(stack_probe::kScanEnd),
					static_cast<unsigned long long>(playerAddr),
					static_cast<long>(stack_probe::last_failure.readable_slots),
					static_cast<long>(stack_probe::last_failure.shaped),
					static_cast<long>(stack_probe::last_failure.vec_bad),
					static_cast<long>(stack_probe::last_failure.astring_bad),
					stack_probe::last_failure.range_exhausted ? 1L : 0L,
					stack_probe::last_failure.scanned_full ? 1L : 0L);
				r3nz_hb::log("stack probe: no champion model found near player", detail);
			}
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

	// ===================================================================
	// 【2027-01-02 issue #5】stack 探针首次成功的同一时刻做 SkinId 测量。
	//
	// 时机是刻意的：此刻 change_skin 尚未写入过任何东西（本函数的所有
	// 调用点都先于 Hooks::init 的 forceApply / GUI 的手动下发），
	// stack->get_skin() 就是服务端下发的原始皮肤 —— 这是 SkinId
	// 解密值校验唯一可靠的参照值。错过这个窗口，我们写的皮肤序号会把
	// "服务端皮肤"和"我们改的皮肤"混在一起，探针就不再可信。
	// ===================================================================
	this->probe_skin_id(player);

	return true;
}

// ===========================================================================
// 【2027-01-02 issue #5】SkinId 的进程内测量
// ===========================================================================
//
// 现象（真机 / issue #5）：
//   1. 豹女、蜘蛛等变身英雄开大后，模型回到自己的皮肤；
//   2. 豹女 W 夹子、蜘蛛的小蜘蛛、劫的影子等召唤物/离体特效不换肤。
//
// 根因：这些路径的皮肤来源不是我们改过的 CharacterDataStack，而是对象上的
// 加密 SkinId 字段（上游 xor_value<std::int32_t>，见 encryption.hpp）。
// 变身时游戏按 SkinId 重推栈记录；召唤物出生时按施法者的 SkinId 决定外观。
// 国服 SIG_SKINID hits=0，这个字段从未被写入 —— 模型换肤（走 stack）正常，
// 皮肤来源在 SkinId 的路径全部保持原样。
//
// 不靠特征码，靠结构判据在玩家对象上就地找。xor_value<int32> 的布局
// （encryption.hpp，#pragma pack(4)，T=int32）：
//
//     +0   u8  xor_key_was_init    必为 1（字段在用）
//     +1   u8  bytes_xor_count     sizeof(T)=4 -> (4-0)/4 = 1
//     +2   u8  bytes_xor_count_8   4 % 4 = 0
//     +4   i32 xor_key
//     +8   u8  value_index         必须 <= 3（表内索引）
//     +12  i32 values_table[4]
//
//     decrypt() = values_table[value_index] ^ ~key   （int32 恰好用满 4 字节）
//
// 校验：解密值必须等于当前真实皮肤。本探针在 change_skin 第一次写入之前
// 运行（由 stack 探针首次成功处调用），此刻 stack->get_skin() 就是服务端
// 下发的原始皮肤 —— 两个互相独立的来源一致才算命中。
//
// 误报概率：四个结构字节（1,1,0,vi<=3）+ 解密值等于特定皮肤序号，联合起来
// 在 24 KiB 扫描窗口内误报概率可忽略；再要求候选恰好唯一才安装。
//
// 安全边界：
//   · 全程只读。唯一写动作是把命中偏移放进 offsets::AIBaseCommon::SkinId。
//   · 找不到 / 多命中 / 结构不符 -> 保持 0。change_skin 的 haveSkinId
//     分支保持关闭，行为与探针存在之前完全一致（零副作用）。
//   · 扫描窗口限制在 player 所在的已提交可读 Region 内，不跨页。
//   · 扫描体独立成函数（无 C++ 对象析构），SEH 兜底。
// ===========================================================================
namespace {

	struct skinid_scan {
		std::uint32_t offsets[8]{};
		int count{ 0 };
		bool ok{ false };
	};

	// 扫描 [start, end) 内所有 4 字节对齐的 xor_value<int32> 候选。
	// start/end 必须落在同一已提交可读 Region 内（调用方保证），
	// SEH 只是最后一道保险。
	skinid_scan scan_skinid_candidates(std::uintptr_t start, std::uintptr_t end, std::int32_t want) noexcept
	{
		skinid_scan r;
		__try {
			for (auto p{ start }; p + 28 <= end; p += 4) {
				std::uint8_t b[28];
				std::memcpy(b, reinterpret_cast<const void*>(p), sizeof(b));

				// 结构判据：见上方布局注释。
				if (b[0] != 1 || b[1] != 1 || b[2] != 0)
					continue;
				if (b[8] > 3)
					continue;

				std::uint32_t key{ 0 }, val{ 0 };
				std::memcpy(&key, b + 4, 4);
				std::memcpy(&val, b + 12 + 4 * b[8], 4);

				// decrypt() = table[vi] ^ ~key（int32 场景）
				if ((val ^ ~key) == static_cast<std::uint32_t>(want)) {
					if (r.count < 8)
						r.offsets[r.count] = static_cast<std::uint32_t>(p - start);
					++r.count;
				}
			}
			r.ok = true;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			r.ok = false;
		}
		return r;
	}

} // namespace

bool Memory::probe_skin_id(AIBaseCommon* player) noexcept
{
	if (this->skinIdProbed)
		return offsets::AIBaseCommon::SkinId != 0;
	this->skinIdProbed = true;

	// 特征码已经解出（外服或未来的国服码命中）：直接沿用，不测量。
	if (offsets::AIBaseCommon::SkinId != 0)
		return true;

	if (!player || !AIBaseCommon::stack_offset_usable()) {
		r3nz_hb::log("skinid probe: SKIP (player or stack offset unusable)");
		return false;
	}

	const auto stack{ player->get_character_data_stack() };
	if (!stack) {
		r3nz_hb::log("skinid probe: SKIP (stack block unreadable)");
		return false;
	}

	// 当前真实皮肤（此刻尚未被我们改过，见调用点注释）。
	const auto owned{ stack->get_skin() };
	if (owned < 0 || owned > 200) {
		r3nz_hb::logv("skinid probe: SKIP (owned skin out of range)", "owned", owned);
		return false;
	}

	const auto playerAddr{ reinterpret_cast<std::uintptr_t>(player) };

	// 扫描窗口限制在 player 起始的已提交可读 Region 内，
	// 且不超过字段偏移上限（与 stack 探针同一上限来源）。
	MEMORY_BASIC_INFORMATION mbi{};
	if (::VirtualQuery(player, &mbi, sizeof(mbi)) != sizeof(mbi)
		|| mbi.State != MEM_COMMIT
		|| (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))
		|| !(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY
			| PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) {
		r3nz_hb::log("skinid probe: SKIP (player region not readable)");
		return false;
	}
	const auto regionEnd{ reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize };
	const auto scanEnd{ std::min<std::uintptr_t>(regionEnd,
		playerAddr + static_cast<std::uintptr_t>(AIBaseCommon::max_field_offset())) };

	const auto scan{ scan_skinid_candidates(playerAddr, scanEnd, owned) };
	if (!scan.ok) {
		r3nz_hb::log("skinid probe: SKIP (fault during scan)");
		return false;
	}
	if (scan.count != 1) {
		// 0 个 = 结构或皮肤来源与本客户端假设不符；多个 = 判据不够唯一。
		// 两种情况都保持 SkinId=0，绝不让 change_skin 拿着候选去赌。
		char detail[128]{};
		wsprintfA(detail, "count=%d owned=%ld", scan.count, static_cast<long>(owned));
		r3nz_hb::log("skinid probe: no unique candidate", detail);
		return false;
	}

	const auto candOff{ static_cast<std::uint64_t>(scan.offsets[0]) };
	if (candOff < 0x10 || candOff >= AIBaseCommon::max_field_offset()) {
		r3nz_hb::log("skinid probe: candidate out of range");
		return false;
	}

	// 复核：按候选偏移再独立读一遍并解密（这一步用 xor_value 自己的
	// decrypt() 实现，与扫描循环的展开逻辑互为印证）。
	bool verified{ false };
	__try {
		auto* xv{ reinterpret_cast<xor_value<std::int32_t>*>(playerAddr + candOff) };
		verified = (xv->decrypt() == owned);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		verified = false;
	}
	if (!verified) {
		r3nz_hb::log("skinid probe: re-read decrypt mismatch");
		return false;
	}

	offsets::AIBaseCommon::SkinId = candOff;

	char detail[160]{};
	wsprintfA(detail, "off=0x%I64X owned=%ld (VFX/pets path now follows change_skin)",
		static_cast<unsigned long long>(candOff), static_cast<long>(owned));
	r3nz_hb::log("skinid probe: FOUND", detail);
	return true;
}
