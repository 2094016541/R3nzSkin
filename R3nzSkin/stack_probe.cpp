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

	// Candidates probed, in the order they are tried.
	//
	// Block 1 -- values R3nzSkin-family clients have shipped with for this field.
	// Block 2 -- dense 4-byte stride over the low object area.
	// Block 3 -- coarser stride further out.
	//
	// Nothing is accepted without the champion-key check, so a wide sweep costs
	// time but cannot corrupt state.
	static constexpr std::uint64_t kPriority[]{
		// block 1: known family values
		0x2C, 0x30, 0x34, 0x38, 0x3C, 0x40, 0x44, 0x48,
		0x4C, 0x50, 0x54, 0x58, 0x5C, 0x60, 0x64, 0x68, 0x70,

		// block 2: dense 4-byte stride, 0x08 .. 0x200
		0x08, 0x0C, 0x10, 0x14, 0x18, 0x1C, 0x20, 0x24, 0x28,
		0x74, 0x78, 0x7C, 0x80, 0x84, 0x88, 0x8C, 0x90, 0x94, 0x98, 0x9C,
		0xA0, 0xA4, 0xA8, 0xAC, 0xB0, 0xB4, 0xB8, 0xBC,
		0xC0, 0xC4, 0xC8, 0xCC, 0xD0, 0xD4, 0xD8, 0xDC,
		0xE0, 0xE4, 0xE8, 0xEC, 0xF0, 0xF4, 0xF8, 0xFC,
		0x100, 0x104, 0x108, 0x10C, 0x110, 0x114, 0x118, 0x11C,
		0x120, 0x124, 0x128, 0x12C, 0x130, 0x134, 0x138, 0x13C,
		0x140, 0x148, 0x150, 0x158, 0x160, 0x168, 0x170, 0x178,
		0x180, 0x188, 0x190, 0x198, 0x1A0, 0x1A8, 0x1B0, 0x1B8,
		0x1C0, 0x1C8, 0x1D0, 0x1D8, 0x1E0, 0x1E8, 0x1F0, 0x1F8,

		// block 3: coarse 0x20 stride, 0x200 .. 0x600
		0x200, 0x220, 0x240, 0x260, 0x280, 0x2A0, 0x2C0, 0x2E0,
		0x300, 0x320, 0x340, 0x360, 0x380, 0x3A0, 0x3C0, 0x3E0,
		0x400, 0x440, 0x480, 0x4C0, 0x500, 0x540, 0x580, 0x5C0,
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
		static constexpr std::uint64_t kDumpOffsets[]{ 0x30, 0x38, 0x40, 0x48, 0x50, 0x58 };
		const auto d{ stack_probe::raw_dump(player, kDumpOffsets, 6) };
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

	// ---- Sanity: is the signature offset even usable? ---------------------
	if (current != 0 && current < 0x1000ull) {
		const auto v{ stack_probe::check_candidate(player, current) };
		if (v.reason == 4 && stack_probe::model_matches_table_row(v.model)) {
			this->stackOffsetProbe = current;
			r3nz_hb::logv("stack probe: signature offset verified", "off",
				static_cast<long long>(current));
			return true;
		}
	}

	r3nz_hb::logv("stack probe: sweeping candidates", "sigOff", static_cast<long long>(current));

	int tried{ 0 };
	int reasonCount[5]{ 0, 0, 0, 0, 0 };   // 1..4 used
	int shaped{ 0 };

	for (const auto off : stack_probe::kPriority) {
		const auto v{ stack_probe::check_candidate(player, off) };
		++tried;
		if (v.reason >= 1 && v.reason <= 4)
			++reasonCount[v.reason];

		if (v.reason != 4)
			continue;
		++shaped;

		if (!stack_probe::model_matches_table_row(v.model)) {
			// Log the first few shaped-but-unmatched models: these are exactly
			// the strings that tell us whether the struct layout is right.
			if (shaped <= 10) {
				char seen[176]{};
				wsprintfA(seen, "off=0x%I64X model=%s len=%ld skin=%ld",
					static_cast<unsigned long long>(off), v.model,
					static_cast<long>(v.len), static_cast<long>(v.skin));
				r3nz_hb::log("stack probe: shaped but not in table", seen);
			}
			continue;
		}

		offsets::AIBaseCommon::CharacterDataStack = off;
		this->stackOffsetProbe = off;

		char detail[192]{};
		wsprintfA(detail, "off=0x%I64X model=%s len=%ld skin=%ld",
			static_cast<unsigned long long>(off), v.model,
			static_cast<long>(v.len), static_cast<long>(v.skin));
		r3nz_hb::log("stack probe: ACCEPTED", detail);
		return true;
	}

	// Failure histogram: this is what turns "readable=0" into an actionable
	// clue next round (wrong offset vs wrong struct layout).
	char detail[200]{};
	wsprintfA(detail, "tried=%ld shaped=%ld r1_unreadable=%ld r2_nullstr=%ld r3_badchars=%ld r4_notintable=%ld",
		static_cast<long>(tried), static_cast<long>(shaped),
		static_cast<long>(reasonCount[1]), static_cast<long>(reasonCount[2]),
		static_cast<long>(reasonCount[3]), static_cast<long>(reasonCount[4]));
	r3nz_hb::log("stack probe: no candidate matched the skin table", detail);
	this->stackOffsetProbe = 0;
	return false;
}
