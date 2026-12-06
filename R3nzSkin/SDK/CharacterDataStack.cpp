#include <cstdint>

#include "../CheatManager.hpp"
#include "../heartbeat.hpp"
#include "../offsets.hpp"

#include "AIBaseCommon.hpp"
#include "CharacterDataStack.hpp"

// ===========================================================================
// 实测偏移驱动的字段访问
// ===========================================================================
//
// 换肤唯一真正生效的动作是"把皮肤序号写进 base_skin.skin，然后调 update(true)"。
// 这两步都依赖 base_skin 在块内的位置。
//
// 探针（stack_probe.cpp）在真机上就地找到 base_skin.model 的 AString，把它相对
// 块起始的偏移写进 offsets::AIBaseCommon::CharacterDataStack_BaseSkin。本文件
// 用这个偏移算字段地址，而不是用 `&base_skin` 这种编译期固定的成员访问。
//
// 为什么必须这样：若真机布局与 SDK 声明不同，`stack->base_skin.skin = skin` 会
// 写到错误的字节上。写错内存比不写更危险 —— 可能改坏相邻字段，表现为游戏
// 行为异常（模型错乱、动作卡住、直接掉线），而且是静默的、没有任何错误码。
// ===========================================================================

namespace {

	// 字段相对 base_skin 起始的间距，来自 SDK/CharacterStackData.hpp：
	//   AString model  +0x00 (0x10 bytes)
	//   PAD(0x10)      +0x10
	//   int32  skin    +0x20
	//   PAD(0x60)      +0x24
	//   int8   gear    +0x84
	constexpr std::uint64_t kSkinFieldFromBaseSkin{ 0x20 };
	constexpr std::uint64_t kGearFieldFromBaseSkin{ 0x84 };

	// 块内任何字段都必须落在块起始后 0xC00 以内。
	// base_skin 实测 0x18，加上 gear 的 0x84 也远小于这个值；
	// 超界说明偏移还没测出来或是错的，一律拒绝。
	constexpr std::uint64_t kMaxBlockSpan{ 0xC00 };

	bool addr_ok(std::uintptr_t a) noexcept
	{
		return a >= 0x10000ull;
	}

} // namespace

std::uint64_t CharacterDataStack::base_skin_offset() noexcept
{
	// 【单一事实来源】委托给 AIBaseCommon::base_skin_offset()。
	// 两处各写一份同样的逻辑迟早会漂移 —— 一处改了另一处忘了，就会出现
	// "写皮肤用的是 0x18、读模型名用的是 0x20"这种静默错位。
	return AIBaseCommon::base_skin_offset();
}

bool CharacterDataStack::layout_verified() noexcept
{
	// 只有测出来的偏移正好是 SDK 声称的 0x18 时，`stack` 这个 std::vector
	// 成员的位置才是可信的。否则它的 clear()/push() 会操作错误的内存。
	//
	// 【注意】未测出时 offsets::AIBaseCommon::CharacterDataStack_BaseSkin == 0，
	// 这里会返回 false。这是**故意的**：
	//   · base_skin_offset() 在未测出时会退回 0x18，读写 skin/gear 仍然照常进行
	//     （它们是单个 int32/int8，即便布局略有偏差，影响面也远小于 vector 操作）
	//   · 但 vector 的 clear()/push() 会改 size/capacity/begin 三个指针，
	//     布局错位时写坏的是堆管理数据，后果是后续崩溃且难以归因
	// 所以在"没测出来"和"测出来不是 0x18"这两种情况下都不做 vector 操作，
	// 换肤主路径（写 base_skin.skin + update(true)）不受影响。
	return offsets::AIBaseCommon::CharacterDataStack_BaseSkin == 0x18;
}

std::uintptr_t CharacterDataStack::base_skin_addr() const noexcept
{
	if (!AIBaseCommon::stack_offset_usable())
		return 0;
	return reinterpret_cast<std::uintptr_t>(this) + base_skin_offset();
}

std::uintptr_t CharacterDataStack::skin_addr() const noexcept
{
	const auto bs{ base_skin_addr() };
	return bs ? bs + kSkinFieldFromBaseSkin : 0;
}

std::uintptr_t CharacterDataStack::gear_addr() const noexcept
{
	const auto bs{ base_skin_addr() };
	return bs ? bs + kGearFieldFromBaseSkin : 0;
}

std::int32_t CharacterDataStack::get_skin() const noexcept
{
	const auto a{ skin_addr() };
	if (!addr_ok(a))
		return -1;

	__try {
		return *reinterpret_cast<const std::int32_t*>(a);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return -1;
	}
}

void CharacterDataStack::set_skin(std::int32_t skin) const noexcept
{
	const auto a{ skin_addr() };
	if (!addr_ok(a))
		return;

	__try {
		*reinterpret_cast<std::int32_t*>(a) = skin;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		static bool once{ false };
		if (!once) { once = true; r3nz_hb::log("CharacterDataStack::set_skin SEH caught"); }
	}
}

std::int8_t CharacterDataStack::get_gear() const noexcept
{
	const auto a{ gear_addr() };
	if (!addr_ok(a))
		return -1;

	__try {
		return *reinterpret_cast<const std::int8_t*>(a);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return -1;
	}
}

void CharacterDataStack::set_gear(std::int8_t gear) const noexcept
{
	const auto a{ gear_addr() };
	if (!addr_ok(a))
		return;

	__try {
		*reinterpret_cast<std::int8_t*>(a) = gear;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		static bool once{ false };
		if (!once) { once = true; r3nz_hb::log("CharacterDataStack::set_gear SEH caught"); }
	}
}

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

	// push 会写 `this` 指向的 vector。只有在实测布局与 SDK 声明一致时
	// `this` 才是真正的 CharacterDataStack 起始，否则这次调用会操作错位内存。
	if (!layout_verified()) {
		static bool once{ false };
		if (!once) { once = true; r3nz_hb::log("CharacterDataStack::push SKIPPED: layout not verified"); }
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
