// stack_probe.cpp -- locate AIBaseCommon::CharacterDataStack inside the process.
//
// ===========================================================================
// WHY THE PREVIOUS APPROACHES ALL FAILED -- read this before changing anything
// ===========================================================================
//
// Attempt 1: sweep a hand-picked offset window (0x08..0x600)
//   Real hardware: tried=125 readable=0.
//
// Attempt 2: widen to a dense sweep of 0x08..0x2000 at 4-byte stride
//   Real hardware: tried=2081 shaped=0 r2_nullstr=1843 r3_badchars=386.
//
// Attempt 3: read imm32 out of the SIG_PLAYER instruction
//     48 8B 3D <disp32>   mov rdi,[rip+disp32]
//     48 85 FF / 74 15    test rdi,rdi / je
//     48 81 C7 <imm32>    add rdi,imm32
//   Real hardware: imm = 448 (0x1C0), but check_candidate(0x1C0) returned
//   reason=3 (model string not champion-shaped).
//
// The common factor in all three failures is the STRUCTURAL ASSUMPTION, not the
// offset search. Every attempt assumed the layout
//
//     CharacterDataStack { std::vector<...> stack; CharacterStackData base_skin; }
//     => base_skin.model.str sits at stack+0x18
//
// and then rejected candidates when that assumption did not hold. 2081
// candidates producing exactly zero model strings is not a coincidence; it
// means the assumption is wrong for this client, not that the offset is far away.
//
// ===========================================================================
// WHAT THIS VERSION DOES INSTEAD
// ===========================================================================
//
// It stops assuming where the data is and instead SEARCHES FOR THE DATA ITSELF.
//
//   1. It has a ground truth it can trust: the compiled skin table contains the
//      173 real champion model names (Ahri, Lux, LeeSin, ...).
//
//   2. For every 8-byte-aligned word P in [player, player+0x4000), if P looks
//      like a readable pointer, it scans the first 64 bytes at P for any of
//      those champion names as a NUL-terminated [A-Za-z0-9_] token.
//
//   3. When a name is found, the word index tells us where the pointer lives
//      relative to the player object, and the byte offset within the pointed-to
//      block tells us where the AString sits.
//
//   A hit means: "player + offset holds a pointer, and that pointer points at a
//   real champion model name". That is exactly the property change_skin needs,
//   and it is verified against real data rather than against an assumed layout.
//
// Once a hit is found the probe also records the surrounding structure so the
// AString header (str/len/cap) and the skin id can be read back the same way
// the game does, without hard-coding their relative positions.
//
// Safety: read-only. Nothing is written to game memory. A wrong candidate can
// only produce a wrong offset, and the champion-name gate makes that unlikely:
// a random readable pointer that also spells an exact champion model name does
// not happen by accident.

#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "CheatManager.hpp"
#include "fnv_hash.hpp"
#include "heartbeat.hpp"
#include "memory.hpp"

namespace stack_probe {

	// How far into the player object to look for the CharacterDataStack pointer.
	static constexpr std::uint64_t kScanStart{ 0x08 };
	static constexpr std::uint64_t kScanEnd{ 0x4000 };

	// How many bytes inside the pointed-to block to search for a model name.
	static constexpr int kBlockBytes{ 96 };

	// A model name is 3..39 chars of [A-Za-z0-9_].
	static constexpr int kMinName{ 3 };
	static constexpr int kMaxName{ 39 };

	struct hit_info {
		bool          found{ false };
		std::uint64_t field_offset{ 0 };   // player + this == pointer to stack block
		std::uint64_t str_offset{ 0 };     // block  + this == model.str
		char          model[64]{};
		std::int32_t  skin{ 0 };
		std::int32_t  gear{ 0 };
		std::uintptr_t block{ 0 };
	};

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

	// Is `s` a champion model name? Checks the character class and length, then
	// confirms the exact string appears in the compiled skin table. The table
	// check is what makes a false positive essentially impossible.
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

		// Must hash onto a table key, and the exact spelling must match one of
		// the model_name values stored there.
		const auto hash{ fnv::hash_runtime(s) };
		const auto it{ cheatManager.database->champions_skins.find(hash) };
		if (it == cheatManager.database->champions_skins.end() || it->second.empty())
			return false;
		for (const auto& info : it->second) {
			if (info.model_name && std::strcmp(info.model_name, s) == 0)
				return true;
		}
		return false;
	}

	// Pure SEH body: POD locals only, safe for __try.
	// Scans the block at `block` for a champion model name starting at any byte.
	static bool find_model_in_block(std::uintptr_t block, char* out, int outSize,
		std::uint64_t* outStrOffset, int* outLen) noexcept
	{
		__try {
			if (!readable(block, kBlockBytes))
				return false;

			const auto p{ reinterpret_cast<const char*>(block) };
			for (int off{ 0 }; off + kMinName < kBlockBytes; ++off) {
				const char c{ p[off] };
				// Cheap pre-filter: a model name starts with an upper-case letter.
				if (c < 'A' || c > 'Z')
					continue;
				if (!is_champion_model(p + off))
					continue;

				// Copy it out.
				int n{ 0 };
				while (n < outSize - 1 && p[off + n]) {
					out[n] = p[off + n];
					++n;
				}
				out[n] = 0;
				*outStrOffset = static_cast<std::uint64_t>(off);
				*outLen = n;
				return true;
			}
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
		return false;
	}

	// Read a pair of int32 at block+off as candidate skin / gear values.
	// CharacterStackData holds skin and gear at fixed spacings after the AString;
	// rather than assume the layout, report whatever plausible values are nearby
	// so the log documents them.
	static void read_nearby_ints(std::uintptr_t block, std::uint64_t strOff,
		std::int32_t& skin, std::int32_t& gear) noexcept
	{
		skin = -1;
		gear = -1;
		__try {
			// skin is the first int32 in 0..200 that appears after the string's
			// own 16-byte AString header.
			const auto base{ block + strOff + 0x10 };
			if (!readable(base, 0x90))
				return;
			for (int i{ 0 }; i < 0x80 / 4; ++i) {
				const auto v{ *reinterpret_cast<const std::int32_t*>(base + i * 4) };
				if (v >= 0 && v <= 200) {
					skin = v;
					// gear is a small int8 further along; take the first 0..15
					// that is not the same slot.
					const auto g{ *reinterpret_cast<const std::int8_t*>(base + 0x64) };
					if (g >= -1 && g <= 15)
						gear = g;
					return;
				}
			}
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			skin = -1;
			gear = -1;
		}
	}

	// Scan the player object for a field that points at a champion model name.
	static hit_info locate(void* playerRaw) noexcept
	{
		hit_info best{};
		if (!playerRaw)
			return best;

		const auto base{ reinterpret_cast<std::uintptr_t>(playerRaw) };

		for (std::uint64_t off{ kScanStart }; off < kScanEnd; off += 8) {
			std::uintptr_t cand{ 0 };
			__try {
				if (!readable(base + off, 8))
					break;            // past the end of the readable region
				cand = *reinterpret_cast<const std::uintptr_t*>(base + off);
			}
			__except (EXCEPTION_EXECUTE_HANDLER) {
				break;
			}
			if (!readable(cand, 8))
				continue;

			char model[64]{};
			std::uint64_t strOff{ 0 };
			int len{ 0 };
			if (!find_model_in_block(cand, model, sizeof(model), &strOff, &len))
				continue;

			best.found = true;
			best.field_offset = off;
			best.str_offset = strOff;
			best.block = cand;
			std::memcpy(best.model, model, sizeof(best.model));
			best.model[sizeof(best.model) - 1] = 0;
			read_nearby_ints(cand, strOff, best.skin, best.gear);
			return best;
		}

		return best;
	}

} // namespace stack_probe

// ---------------------------------------------------------------------------
// Entry point. Called from the render path as soon as a player pointer exists.
// ---------------------------------------------------------------------------
bool Memory::probe_character_data_stack(AIBaseCommon* player) noexcept
{
	if (!player)
		return false;

	if (this->stackOffsetProbed && this->stackOffsetProbe != 0)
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
		// 【2026-12-06 兜底】直接扫玩家对象失败时，重新从 SIG_PLAYER 槽位读一次
		// 玩家指针再扫。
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
				this->stackOffsetProbe = h2.field_offset;
				this->stackOffsetProbed = true;
				if (h2.str_offset != 0)
					this->modelStrOffsetProbe = h2.str_offset;

				char ok[220]{};
				wsprintfA(ok,
					"fieldOff=0x%I64X strOff=0x%I64X block=0x%I64X model=%s skin=%ld gear=%ld (refreshed player)",
					static_cast<unsigned long long>(h2.field_offset),
					static_cast<unsigned long long>(h2.str_offset),
					static_cast<unsigned long long>(h2.block),
					h2.model, static_cast<long>(h2.skin), static_cast<long>(h2.gear));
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

	// Install the field offset. This is the value change_skin needs: it is the
	// distance from the player object to the CharacterDataStack block, verified
	// by the fact that the block contains a real champion model name.
	offsets::AIBaseCommon::CharacterDataStack = h.field_offset;
	this->stackOffsetProbe = h.field_offset;
	this->stackOffsetProbed = true;
	if (h.str_offset != 0)
		this->modelStrOffsetProbe = h.str_offset;

	{
		char detail[220]{};
		wsprintfA(detail,
			"fieldOff=0x%I64X strOff=0x%I64X block=0x%I64X model=%s skin=%ld gear=%ld",
			static_cast<unsigned long long>(h.field_offset),
			static_cast<unsigned long long>(h.str_offset),
			static_cast<unsigned long long>(h.block),
			h.model, static_cast<long>(h.skin), static_cast<long>(h.gear));
		r3nz_hb::log("stack probe: FOUND", detail);
	}

	// If the model sits somewhere other than the assumed +0x18 inside the block,
	// record it: the AString accessor in SDK/CharacterDataStack.hpp uses the
	// struct layout, so a mismatch here must be visible.
	if (h.str_offset != 0x18) {
		char detail[128]{};
		wsprintfA(detail, "strOff=0x%I64X (assumed 0x18) -- layout differs",
			static_cast<unsigned long long>(h.str_offset));
		r3nz_hb::log("stack probe: WARNING", detail);
	}

	return true;
}
