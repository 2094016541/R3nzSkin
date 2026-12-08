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

	// gear 相对 **AString 起点** 的偏移。与 skin 不同，gear 目前仍按 SDK 的
	// 0x84 推算 —— 但只有布局已验证（strOff == 0x18）时才允许使用，
	// 否则返回 0 让调用方跳过。炫彩只影响外观细节，不值得为它冒写错内存的风险。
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
	// 只有测出的 AString 偏移正好是 SDK 声称的 0x18 时，`stack` 这个
	// std::vector 成员的位置才是可信的。
	//
	// 【2026-12-06 语义澄清】这个判断管的是"**我们自己**能否直接按 SDK 布局
	// 操作成员"，不是"游戏能否操作"。区别很重要：
	//   · stack.clear() / stack.front()  —— 我们自己按声明布局读写 vector
	//     -> 布局不符时必然错位，必须拦
	//   · push() / update()              —— 游戏自己的函数，按真实布局工作
	//     -> 只要 this 正确就安全，不该拦
	// 上一版把 push 也拦掉了，正好堵死了唯一可靠的下发路径。
	//
	// 未测出时（== 0）同样返回 false：此时退回 0x18 只是给读模型名用的兜底，
	// 不足以证明 vector 位置可信。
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
	if (!bs)
		return 0;

	// 【2026-12-06 已由真机 dump 证实】skin 在 base_skin.model 之后 0x20。
	//
	// bs 指向的是 base_skin.model 这个 AString（块内 +0x18）。真机 dump 逐字段
	// 核对结果（block 取 dump+0x70，即 player+0x3648）：
	//
	//   +0x18  AString str/len/cap = 0x26B10CB0 / 4 / 5   -> "Jinx"
	//   +0x38  int32 skin          = 0                    -> 原皮
	//   +0x9C  int8  gear          = -1                   -> 无炫彩
	//
	// 0x18 + 0x20 = 0x38 ✓，0x18 + 0x84 = 0x9C ✓。所以 SDK 的间距声明是对的。
	//
	// 上一版要求 CharacterDataStack_Skin 非零才返回地址，那是建立在
	// "strOff=0x88、布局与 SDK 不同"这个**错误判断**之上的。现在基址已修正
	// 为 0x3648、strOff=0x18，SDK 布局成立，间距可以直接用。
	constexpr std::uint64_t kSkinFromAString{ 0x20 };
	return bs + kSkinFromAString;
}

std::uintptr_t CharacterDataStack::gear_addr() const noexcept
{
	// 只有布局已验证（测出 strOff == 0x18）时才敢按 0x84 推算 gear。
	// 真机 strOff=0x88 时这里返回 0，set_gear() 静默跳过 —— 炫彩是次要
	// 功能，不能为它冒写坏相邻字段的风险。
	if (!layout_verified())
		return 0;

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

	// 【2026-12-06】写入后立刻回读，确认真的写进去了。
	//
	// 为什么要回读：skin 偏移是探针"搜索"出来的（找 AString 之后第一个落在
	// [0,200] 的 int32），不是从指令里解出来的。搜索有可能命中相邻字段。
	// 回读能把"写到了但写错位置"与"确实写入成功"区分开。
	//
	// 日志刻意放在 __try **之外**：SEH 块里带 static 局部变量 + 变参函数
	// 会被 MSVC 判为需要栈展开（C2712），之前那版因此整段被优化掉，
	// 二进制里连字符串都没有 —— 看起来"加了日志"，实际一条也打不出来。
	std::int32_t echo{ -1 };
	bool ok{ false };

	__try {
		auto* const p{ reinterpret_cast<std::int32_t*>(a) };
		*p = skin;
		echo = *p;
		ok = true;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		ok = false;
	}

	if (!ok) {
		static bool once{ false };
		if (!once) { once = true; r3nz_hb::log("CharacterDataStack::set_skin SEH caught"); }
		return;
	}

	if (echo != skin) {
		static bool once{ false };
		if (!once) {
			once = true;
			char detail[128]{};
			wsprintfA(detail, "addr=0x%I64X want=%ld got=%ld",
				static_cast<unsigned long long>(a),
				static_cast<long>(skin), static_cast<long>(echo));
			r3nz_hb::log("set_skin read-back MISMATCH (skin offset likely wrong)", detail);
		}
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

// ===========================================================================
// 【2026-12-07 死亡重生后皮肤重置修复】stack 首元素的 skin
// ===========================================================================
//
// 真机反馈：选中皮肤 13，死亡重生后外观回到默认皮肤，而菜单仍认为用的是 13；
// 此时按 PageDown 会切到 14 —— 说明 GUI 侧状态没漂移，是**游戏侧的外观重建**
// 用了另一份数据。
//
// 根因：我们只写了 base_skin.skin。游戏在重生时用 stack(vector) 里的记录重建
// 角色外观，而那份记录仍是游戏开局写入的默认值 —— 因为
// SIG_DATASTACK_PUSH 在国服 hits=0，push() 从未执行过，stack 里根本没有我们
// 的条目。于是"写 base_skin 能立刻看到变化，但一重生就被 stack 覆盖回去"。
//
// 修法：下发时把 stack 首元素的 skin 一并对齐到目标皮肤（见
// AIBaseCommon::change_skin），并在 render() 里加一层漂移看护
// （见 Hooks.cpp 的 reapply_if_drifted）兜住游戏其它路径的重置。
// ===========================================================================

namespace {

	// CharacterStackData（stack 的元素）相对元素起始的字段间距：
	//   AString model +0x00 (0x10 字节)
	//   PAD(0x10)     +0x10
	//   int32 skin    +0x20
	//   PAD(0x60)
	//   int8 gear     +0x84
	//
	// 本文件只用得到 skin 这一处，且只在 layout_verified()（AString 在块内
	// 0x18 == SDK 声明）时使用，此时这份间距与真机一致。
	constexpr std::uint64_t kStackEntrySkin{ 0x20 };

	// 元素数上限。正常英雄 1~3 个（原始形态 + 变形/技能形态），32 已经远超
	// 任何真实情况；超过只可能是 vector 的三个指针读到了别的东西。
	constexpr std::size_t kStackMaxEntries{ 32 };

} // namespace

bool CharacterDataStack::front_entry_usable() const noexcept
{
	// layout_verified() 为假时 `stack` 这个成员的位置不可信 —— 此时既不能
	// 读也不能写，必须放弃（宁可"重生后仍会重置"，也不能写错内存）。
	if (!layout_verified())
		return false;

	bool ok{ false };

	// 只读 vector 自身的三个指针（都在对象块内，块本身已验证可读），
	// 不做任何解引用，所以这个探测本身不会触发访问冲突。
	__try {
		const auto n{ this->stack.size() };
		const auto first{ reinterpret_cast<std::uintptr_t>(this->stack.data()) };
		ok = n > 0 && n <= kStackMaxEntries && first >= 0x10000ull;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		ok = false;
	}

	return ok;
}

std::int32_t CharacterDataStack::get_front_skin() const noexcept
{
	if (!front_entry_usable())
		return -1;

	std::int32_t v{ -1 };

	__try {
		const auto elem{ reinterpret_cast<std::uintptr_t>(this->stack.data()) };
		v = *reinterpret_cast<const std::int32_t*>(elem + kStackEntrySkin);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		v = -1;
	}

	return v;
}

bool CharacterDataStack::set_front_skin(std::int32_t skin) const noexcept
{
	if (!front_entry_usable()) {
		// 这条日志是"重生后为什么仍会回到默认皮肤"的直接证据：
		// 它一旦出现，说明 stack 不可操作，防重置这一层在本局是关着的，
		// 只剩 render() 的漂移看护在兜。
		static bool once{ false };
		if (!once) {
			once = true;
			r3nz_hb::log("change_skin: stack front entry unusable (respawn reset NOT prevented)");
		}
		return false;
	}

	bool ok{ false };

	__try {
		const auto elem{ reinterpret_cast<std::uintptr_t>(this->stack.data()) };
		auto* const p{ reinterpret_cast<std::int32_t*>(elem + kStackEntrySkin) };
		*p = skin;
		ok = (*p == skin);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		ok = false;
	}

	// 回读不符不刷屏：只在第一次留痕。它意味着元素布局与 SDK 声明不符，
	// 写进的是别的字段 —— 必须能被看见。
	static bool mismatchOnce{ false };
	if (!ok && !mismatchOnce) {
		mismatchOnce = true;
		r3nz_hb::log("set_front_skin echo MISMATCH (stack element layout wrong)");
	}

	return ok;
}

bool CharacterDataStack::front_matches(std::int32_t skin) const noexcept
{
	// 不可用时返回 true（= 不把它当漂移），这样调用方的幂等短路与漂移判定
	// 都不会因为"读不到"而误判。
	const auto cur{ get_front_skin() };
	return cur < 0 || cur == skin;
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

	// 【2026-12-06 重要修正】这里**不再**用 layout_verified() 拦截。
	//
	// 之前的理由是"布局与 SDK 声明不符时，vector 的位置不可信"。那个理由对
	// **我们自己直接操作 stack(stack.clear()/front())** 成立，但对 push 不成立：
	// push 是游戏自己的函数，它按**自己的真实布局**去写这个对象的 vector，
	// 不需要我们理解布局。我们只要把正确的 this（块起始地址）传进去即可。
	//
	// 真机 strOff=0x88 != 0x18，旧代码因此把 push 整个拦掉，结果
	// base_skin.skin 写了、但 stack 里没有对应记录，update() 无事可做 ——
	// 外观始终不变。这正是"写入成功却看不出变化"的直接原因。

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
