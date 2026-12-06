// stack_probe.cpp -- measure AIBaseCommon::CharacterDataStack inside the process.
//
// WHY THIS FILE EXISTS
//   The shipped League of Legends.exe is packed by ACE: every section is named
//   ".ace" and the code bytes on disk are encrypted (tools/sigcheck/
//   compare_disk_vs_runtime.py shows 15/15 and 16/16 bytes differing from what
//   the live process sees). Static derivation from the file is impossible, so
//   the offset has to be measured at runtime.
//
//   On top of that, SIG_CHARDATASTACK matches `48 8D 8D .. 44 8B 8C ..` inside a
//   function that builds a *stack local* at [rbp+0x3648]. memory.cpp stores that
//   as an RVA because the signature entry has sub_base=false, so
//   offsets::AIBaseCommon::CharacterDataStack ends up as 0x1402D0F1A -- an
//   absolute address. Adding it to a player pointer yields player+5.4 GiB.
//
// STRUCT LAYOUT (this is what the probe validates against)
//
//   AString               = { const char* str; int32 len; int32 cap; }   0x10
//   CharacterStackData    = { AString model; PAD(0x10) int32 skin;
//                             PAD(0x60) int8 gear; PAD(0x7) }             0x8C
//   CharacterDataStack    = { std::vector<CharacterStackData> stack;     0x18
//                             CharacterStackData base_skin; }
//
//   so relative to the CharacterDataStack:
//     stack+0x18  base_skin.model.str
//     stack+0x20  base_skin.model.len
//     stack+0x24  base_skin.model.cap
//     stack+0x38  base_skin.skin          (= 0x18 + 0x20)
//     stack+0x9C  base_skin.gear          (= 0x18 + 0x84)
//
// HOW THE MEASUREMENT WORKS
//   Two stages, because a single-stage probe already produced a false negative
//   (tried=125 readable=0) and gave no way to tell "wrong offset" apart from
//   "wrong struct layout".
//
//   Stage 1 (raw dump): for a few candidate offsets, dump the first 0x60 bytes
//   and every pointer inside that range that points into readable memory.
//   Written to the log so the real layout becomes evidence, not a guess.
//
//   Stage 2 (validated sweep): accept a candidate only if the model string is a
//   champion model, the AString length is self-consistent, and the model name
//   hashes onto one of the 173 compiled champion keys.

#include <Windows.h>
#include <cstdint>
#include <cstring>

#include "CheatManager.hpp"
#include "fnv_hash.hpp"
#include "heartbeat.hpp"
#include "memory.hpp"

namespace stack_probe {

	// ------------------------------------------------------------------
	// Candidate sweep: FULL range, not a guessed window.
	//
	// History: the first version tried a hand-picked list (0x08..0x600) and
	// reported readable=0 across 125 candidates. 0 readable is not a plausible
	// result for a correct player pointer -- either the window missed the field
	// or the struct layout was wrong. Guessing a window again would repeat the
	// same dead end, so this version sweeps the whole plausible object extent at
	// 4-byte stride and lets the champion-key gate do the filtering.
	//
	// Cost: 0x2000/4 = 2048 candidates. Each one is a VirtualQuery plus a few
	// reads, so the worst case is a few milliseconds -- negligible, and it runs
	// once per process (stackOffsetProbed latches).
	//
	// Safety: nothing is written to the game. A candidate is only ever read,
	// and only accepted if the model name hashes onto one of the 173 compiled
	// champion keys. A wrong candidate therefore cannot alter game state.
	static constexpr std::uint64_t kSweepStart{ 0x08 };
	static constexpr std::uint64_t kSweepEnd{ 0x2000 };
	static constexpr std::uint64_t kSweepStride{ 4 };

	// A short list of high-probability offsets tried first, so the common case
	// finishes before the sweep. Values seen across R3nzSkin-family clients.
	static constexpr std::uint64_t kPriority[]{
		0x2C, 0x30, 0x34, 0x38, 0x3C, 0x40, 0x44, 0x48,
		0x4C, 0x50, 0x54, 0x58, 0x5C, 0x60, 0x64, 0x68, 0x70,
		0x80, 0x88, 0x90, 0xA0, 0xA8, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0,
		0x100, 0x110, 0x120, 0x140, 0x160, 0x180, 0x1A0, 0x1C0,
	};

	// Is a 64-bit value plausibly a pointer into this process' readable memory?
	static bool ptr_readable(std::uintptr_t p, std::size_t n) noexcept
	{
		if (p < 0x10000ull)
			return false;
		MEMORY_BASIC_INFORMATION mbi{};
		if (::VirtualQuery(reinterpret_cast<LPCVOID>(p), &mbi, sizeof(mbi)) != sizeof(mbi))
			return false;
		if (mbi.State != MEM_COMMIT)
			return false;
		const DWORD prot{ mbi.Protect & 0xFF };
		if (prot & (PAGE_NOACCESS | PAGE_GUARD))
			return false;
		const auto regionEnd{ reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize };
		if (p + n > regionEnd)
			return false;
		constexpr DWORD bad{ PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY
			| PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY };
		return (mbi.Protect & bad) != 0;
	}

	// ------------------------------------------------------------------
	// Stage 1: raw dump. Pure SEH body, POD locals only (no C2712).
	// ------------------------------------------------------------------
	struct dump_result {
		int  dumped{ 0 };
		char text[1400]{};
		int  len{ 0 };
	};

	static void dump_append(dump_result& d, const char* s) noexcept
	{
		while (*s && d.len < static_cast<int>(sizeof(d.text)) - 1)
			d.text[d.len++] = *s++;
		d.text[d.len] = 0;
	}

	static void dump_append_hex(dump_result& d, std::uint64_t v) noexcept
	{
		char t[20]{};
		int  k{ 0 };
		if (v == 0) t[k++] = '0';
		while (v) { const int n{ static_cast<int>(v & 0xF) };
			t[k++] = static_cast<char>(n < 10 ? '0' + n : 'A' + n - 10); v >>= 4; }
		dump_append(d, "0x");
		while (k > 0) { char c[2]{ t[--k], 0 }; dump_append(d, c); }
	}

	static dump_result raw_dump(void* playerRaw,
		const std::uint64_t* offsets, int count) noexcept
	{
		dump_result d{};
		if (!playerRaw)
			return d;

		const auto base{ reinterpret_cast<std::uintptr_t>(playerRaw) };

		__try {
			for (int i{ 0 }; i < count && i < 8; ++i) {
				const auto off{ offsets[i] };
				const auto obj{ base + off };
				if (!ptr_readable(obj, 0x60))
					continue;

				dump_append(d, "\n  [dump off=");
				dump_append_hex(d, off);
				dump_append(d, "]");

				// 6 rows of 16 bytes
				for (int row{ 0 }; row < 6; ++row) {
					dump_append(d, " | ");
					for (int col{ 0 }; col < 16; ++col) {
						const auto byte{ *reinterpret_cast<const std::uint8_t*>(obj + row * 16 + col) };
						constexpr char hex[] = "0123456789ABCDEF";
						char pair[3]{ hex[(byte >> 4) & 0xF], hex[byte & 0xF], 0 };
						dump_append(d, pair);
					}
				}

				// Any 8-byte aligned word in the first 0x60 that looks like a
				// pointer, plus the first 40 bytes it points at when printable.
				for (int w{ 0 }; w < 12; ++w) {
					const auto word{ *reinterpret_cast<const std::uint64_t*>(obj + w * 8) };
					if (!ptr_readable(static_cast<std::uintptr_t>(word), 8))
						continue;
					dump_append(d, "\n    +");
					dump_append_hex(d, static_cast<std::uint64_t>(w * 8));
					dump_append(d, " -> ");
					dump_append_hex(d, word);
					const auto str{ reinterpret_cast<const char*>(word) };
					if (ptr_readable(word, 40)) {
						dump_append(d, " \"");
						for (int c{ 0 }; c < 40; ++c) {
							const char ch{ str[c] };
							if (ch == 0) break;
							if (ch < 0x20 || ch > 0x7E) { dump_append(d, "?"); continue; }
							char one[2]{ ch, 0 };
							dump_append(d, one);
						}
						dump_append(d, "\"");
					}
				}
				d.dumped++;
			}
			return d;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			dump_result bad{};
			return bad;
		}
	}

	// ------------------------------------------------------------------
	// Stage 2: validated candidate check.
	//
	// WHY THE CHECKS ARE ORDERED THIS WAY
	//   The previous version required ALL of {readable vector, non-null str,
	//   exact AString len agreement, skin in 0..200} before counting a candidate
	//   as "readable". Real hardware returned readable=0 across 125 candidates,
	//   which is implausible for a correct player pointer -- it means the struct
	//   assumptions are off somewhere, and the old code could not say WHERE.
	//
	//   This version records a *reason code* instead, so the log distinguishes:
	//     1 = stack region unreadable          (wrong offset entirely)
	//     2 = model.str null or unreadable     (offset lands in a scalar field)
	//     3 = model string not champion-shaped (offset lands on other data)
	//     4 = model shaped but not in skin table
	//     ok -> accepted
	//
	//   Notably the vector-triad check is GONE. A CharacterDataStack with an
	//   empty vector has begin==end==capacity==nullptr, and a partially built
	//   one can have begin set while end/cap lag; treating that as "invalid"
	//   rejected the real object. The champion-key check below is the strong
	//   discriminator anyway.
	// ------------------------------------------------------------------
	struct probe_result {
		int          reason{ 1 };
		const char*  model{ nullptr };
		std::int32_t skin{ 0 };
		std::int32_t len{ 0 };
	};

	static probe_result check_candidate(void* playerRaw, std::uint64_t off) noexcept
	{
		probe_result r{};
		if (!playerRaw)
			return r;

		const auto base{ reinterpret_cast<std::uintptr_t>(playerRaw) };

		__try {
			const auto stack{ base + off };
			// Only the model AString header must be readable here: str/len/cap.
			if (!ptr_readable(stack + 0x18, 0x10)) {
				r.reason = 1;
				return r;
			}

			// base_skin.model.str at stack+0x18, len at +0x20, cap at +0x24
			const auto str{ *reinterpret_cast<const char* const*>(stack + 0x18) };
			if (!str || !ptr_readable(reinterpret_cast<std::uintptr_t>(str), 8)) {
				r.reason = 2;
				return r;
			}

			const auto len{ *reinterpret_cast<const std::int32_t*>(stack + 0x20) };
			const auto cap{ *reinterpret_cast<const std::int32_t*>(stack + 0x24) };

			// Walk the string up to the terminator. A champion model name is
			// [A-Za-z0-9_] and 3..39 chars.
			int seen{ 0 };
			for (; seen <= 40; ++seen) {
				if (!ptr_readable(reinterpret_cast<std::uintptr_t>(str) + seen, 1)) {
					r.reason = 3;
					return r;
				}
				const char c{ str[seen] };
				if (c == 0)
					break;
				const bool ok{ (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
					|| (c >= '0' && c <= '9') || c == '_' };
				if (!ok) {
					r.reason = 3;
					return r;
				}
			}
			if (seen < 3 || seen >= 40) {
				r.reason = 3;
				return r;
			}
			if (str[0] < 'A' || str[0] > 'Z') {
				r.reason = 3;
				return r;
			}

			// AString bookkeeping: len may be stale on this client, so it only
			// has to be either consistent or simply plausible.
			if (len != seen && (len < 3 || len > 39)) {
				r.reason = 3;
				return r;
			}
			if (cap != 0 && (cap < 0 || cap > 512)) {
				r.reason = 3;
				return r;
			}

			// base_skin.skin at stack+0x38 (0x18 + 0x20), NOT 0x30.
			// Read it, but do not require it to be in range at this stage --
			// the champion-key check is the real gate, and a stale skin value
			// should not veto an otherwise correct candidate.
			std::int32_t skin{ -1 };
			if (ptr_readable(stack + 0x38, 4))
				skin = *reinterpret_cast<const std::int32_t*>(stack + 0x38);

			r.reason = 4;              // shaped correctly; caller applies the gate
			r.model = str;
			r.skin = skin;
			r.len = seen;
			return r;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			probe_result bad{};
			bad.reason = 1;
			return bad;
		}
	}

	// Champion-key discriminator: a wrong candidate would have to land on a
	// readable pointer that also spells one of the 173 real champion keys.
	static bool model_matches_table_row(const char* model) noexcept
	{
		if (!model)
			return false;
		const auto hash{ fnv::hash_runtime(model) };
		const auto it{ cheatManager.database->champions_skins.find(hash) };
		if (it == cheatManager.database->champions_skins.end() || it->second.empty())
			return false;
		for (const auto& info : it->second) {
			if (info.model_name && std::strcmp(info.model_name, model) == 0)
				return true;
		}
		return false;
	}

} // namespace stack_probe

bool Memory::probe_character_data_stack(AIBaseCommon* player) noexcept
{
	if (!player)
		return false;

	if (this->stackOffsetProbed)
		return this->stackOffsetProbe != 0;

	this->stackOffsetProbed = true;

	// ===================================================================
	// 【2026-12-06 关键修复】先从 SIG_PLAYER 的指令里直接解出偏移。
	//
	// 这一步必须排在所有扫描之前：它不需要扫、不需要猜，直接读游戏
	// 自己在用的 `add rdi, imm32`。真机 14:32 的日志证明扫描法彻底走不通：
	//     tried=2081 shaped=0 r1_unreadable=0 r2_nullstr=1843 r3_badchars=238 r4_notintable=0
	// 2081 个候选里没有一个能读出模型名，说明真实的 CharacterDataStack
	// 不在 [0, 0x2000) 这个窗口里 —— 继续扩大窗口只是换一个猜法。
	// ===================================================================
	{
		const auto recovered{ this->recover_stack_offset_from_player_sig(nullptr) };
		if (recovered != 0) {
			r3nz_hb::logv("stack probe: offset from SIG_PLAYER imm", "off",
				static_cast<long long>(recovered));
		} else {
			r3nz_hb::log("stack probe: SIG_PLAYER imm unavailable, will sweep");
		}
	}

	const auto current{ offsets::AIBaseCommon::CharacterDataStack };

	// ---- Stage 1: raw dump, so the layout becomes evidence ----------------
	{
		char detail[160]{};
		wsprintfA(detail, "player=0x%I64X sigOff=0x%I64X",
			static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(player)),
			static_cast<unsigned long long>(current));
		r3nz_hb::log("stack probe: BEGIN", detail);
	}

	{
		// Dump the regions most likely to hold CharacterDataStack. The previous
		// list only covered 0x30..0x58, which is why a real offset outside that
		// window could never be observed. The SIG_PLAYER imm is applied first
		// (above), so this dump is diagnostic evidence rather than the search.
		static constexpr std::uint64_t kDumpOffsets[]{
			0x30, 0x38, 0x40, 0x48, 0x50, 0x58,
			0x100, 0x200, 0x300, 0x400, 0x500, 0x600,
		};
		const auto d{ stack_probe::raw_dump(player, kDumpOffsets, 12) };
		char head[96]{};
		wsprintfA(head, "dumped=%ld (see following lines)", static_cast<long>(d.dumped));
		r3nz_hb::log("stack probe: RAW DUMP", head);

		// The dump is multi-line; emit it line by line so each heartbeat record
		// stays a single \r\n-terminated entry.
		const char* p{ d.text };
		while (*p) {
			const char* nl{ p };
			while (*nl && *nl != '\n') ++nl;
			char line[320]{};
			const auto n{ static_cast<int>(nl - p) };
			if (n > 0 && n < static_cast<int>(sizeof(line))) {
				std::memcpy(line, p, static_cast<std::size_t>(n));
				line[n] = 0;
				if (line[0])
					r3nz_hb::log("  du", line);
			}
			p = (*nl == '\n') ? nl + 1 : nl;
		}
	}

	// ---- 优先验证刚从 SIG_PLAYER 指令里解出的偏移 ------------------------
	//
	// 这个偏移来自游戏自己的代码，可信度远高于任何扫描结果。因此校验标准
	// 放宽到"模型名形状合法"即可，不再强制命中编译进来的皮肤表 ——
	// 皮肤表可能因大小写/前缀差异而 miss，那不该否决一个由游戏指令
	// 直接给出的偏移。
	if (current != 0 && current < 0x100000ull) {
		const auto v{ stack_probe::check_candidate(player, current) };
		if (v.reason == 4) {
			this->stackOffsetProbe = current;
			char detail[192]{};
			wsprintfA(detail, "off=0x%I64X model=%s len=%ld skin=%ld (from SIG_PLAYER imm)",
				static_cast<unsigned long long>(current), v.model,
				static_cast<long>(v.len), static_cast<long>(v.skin));
			r3nz_hb::log("stack probe: ACCEPTED", detail);

			// 顺带记录它是否也在皮肤表里，便于判断后续匹配问题。
			r3nz_hb::logv("stack probe: model in skin table", "v",
				stack_probe::model_matches_table_row(v.model) ? 1 : 0);
			return true;
		}

		// reason 1/2/3 说明这个偏移读不出模型名，记录下来继续扫描兜底。
		char miss[128]{};
		wsprintfA(miss, "off=0x%I64X reason=%d",
			static_cast<unsigned long long>(current), v.reason);
		r3nz_hb::log("stack probe: SIG_PLAYER imm not usable", miss);
	}

	r3nz_hb::logv("stack probe: sweeping candidates", "sigOff", static_cast<long long>(current));

	int tried{ 0 };
	int reasonCount[5]{ 0, 0, 0, 0, 0 };   // 1..4 used
	int shaped{ 0 };

	// One candidate evaluation shared by the priority pass and the full sweep.
	auto try_offset = [&](std::uint64_t off) -> bool {
		const auto v{ stack_probe::check_candidate(player, off) };
		++tried;
		if (v.reason >= 1 && v.reason <= 4)
			++reasonCount[v.reason];

		if (v.reason != 4)
			return false;
		++shaped;

		if (!stack_probe::model_matches_table_row(v.model)) {
			// Log the first few shaped-but-unmatched models: these are exactly
			// the strings that tell us whether the struct layout is right.
			if (shaped <= 12) {
				char seen[176]{};
				wsprintfA(seen, "off=0x%I64X model=%s len=%ld skin=%ld",
					static_cast<unsigned long long>(off), v.model,
					static_cast<long>(v.len), static_cast<long>(v.skin));
				r3nz_hb::log("stack probe: shaped but not in table", seen);
			}
			return false;
		}

		offsets::AIBaseCommon::CharacterDataStack = off;
		this->stackOffsetProbe = off;

		char detail[192]{};
		wsprintfA(detail, "off=0x%I64X model=%s len=%ld skin=%ld",
			static_cast<unsigned long long>(off), v.model,
			static_cast<long>(v.len), static_cast<long>(v.skin));
		r3nz_hb::log("stack probe: ACCEPTED", detail);
		return true;
	};

	// Pass 1: high-probability offsets (fast path).
	for (const auto off : stack_probe::kPriority) {
		if (try_offset(off))
			return true;
	}

	// Pass 2: exhaustive sweep over the whole plausible object extent.
	//
	// The priority list is only a shortcut. Restricting the search to a guessed
	// window is what produced the uninformative "readable=0" result earlier, so
	// the sweep covers everything and the champion-key gate does the filtering.
	r3nz_hb::log("stack probe: entering full sweep");
	for (std::uint64_t off{ stack_probe::kSweepStart };
		off < stack_probe::kSweepEnd;
		off += stack_probe::kSweepStride)
	{
		if (try_offset(off))
			return true;
	}

	// Failure histogram: this is what turns "readable=0" into an actionable
	// clue next round (wrong offset vs wrong struct layout).
	char detail[220]{};
	wsprintfA(detail,
		"tried=%ld shaped=%ld r1_unreadable=%ld r2_nullstr=%ld r3_badchars=%ld r4_notintable=%ld sweepEnd=0x%I64X",
		static_cast<long>(tried), static_cast<long>(shaped),
		static_cast<long>(reasonCount[1]), static_cast<long>(reasonCount[2]),
		static_cast<long>(reasonCount[3]), static_cast<long>(reasonCount[4]),
		static_cast<unsigned long long>(stack_probe::kSweepEnd));
	r3nz_hb::log("stack probe: no candidate matched the skin table", detail);
	this->stackOffsetProbe = 0;
	return false;
}
