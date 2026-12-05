#include <cstdint>

#include "../CheatManager.hpp"
#include "../Offsets.hpp"
#include "../heartbeat.hpp"

#include "CharacterDataStack.hpp"

// 【2026-12-05】这两个函数指针一旦未解析（offset == 0），
// `base + 0` 就是 PE 头，调用它会直接把游戏跳进无效代码 -> 崩溃。
// 国服特征码缺失时这是必然发生的路径，所以必须在调用前严格校验。
static inline bool fn_ok(std::uint64_t off, std::uintptr_t base) noexcept
{
	return off != 0 && off < 0x10000000ull && base != 0;
}

void CharacterDataStack::push(const char* model, const std::int32_t skin) const noexcept
{
	using push_t = __int64(__fastcall*)(std::uintptr_t, const char*, std::int32_t, std::int32_t, bool, bool, bool, bool, bool, bool, std::int8_t, const char*, std::int32_t, const char*, std::int32_t, bool, std::int32_t);

	const auto base{ cheatManager.memory->base };
	const auto off{ offsets::functions::CharacterDataStack__Push };
	if (!fn_ok(off, base)) {
		// 每到一次只记一次，避免每帧刷屏
		static bool once{ false };
		if (!once) { once = true; r3nz_hb::log("CharacterDataStack::push SKIPPED: SIG_DATASTACK_PUSH unresolved"); }
		return;
	}

	static const auto _push{ reinterpret_cast<push_t>(base + off) };
	_push(std::uintptr_t(this), model, skin, 0, false, false, false, false, true, false, -1, "\x00", 0, "\x00", 0, false, 1);
}

void CharacterDataStack::update(const bool change) const noexcept
{
	const auto base{ cheatManager.memory->base };
	const auto off{ offsets::functions::CharacterDataStack__Update };
	if (!fn_ok(off, base)) {
		static bool once{ false };
		if (!once) { once = true; r3nz_hb::log("CharacterDataStack::update SKIPPED: SIG_DATASTACK_UPDATE unresolved"); }
		return;
	}

	static const auto _update{ reinterpret_cast<__int64(__fastcall*)(std::uintptr_t, bool)>(base + off) };
	_update(std::uintptr_t(this), change);
}
