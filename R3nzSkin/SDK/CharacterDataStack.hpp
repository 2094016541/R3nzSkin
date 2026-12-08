#pragma once

#include <cstdint>
#include <vector>

#include "CharacterStackData.hpp"

// ===========================================================================
// 【2026-12-06 重要】这个类的字段不再被直接访问
// ===========================================================================
//
// 结构体声明保留了 SDK 原始布局（std::vector 0x18 + CharacterStackData），
// 因为它是"块内字段应该在哪个位置"的**假设**，也是探针的第一优先候选。
//
// 但换肤路径**不再**用 stack->base_skin.skin 这种直接成员访问：
// 探针会在真机上就地测出 base_skin 相对块起始的真实偏移，若它与 0x18 不符，
// 直接成员访问就会写到错误的字节上（写错的内存比不写更危险 —— 可能改坏
// 无关字段导致游戏行为异常）。
//
// 所以全部改成下面的访问器。默认偏移 0x18 时，它们算出来的地址与直接成员
// 访问**逐字节相同**；偏移不同时，它们把写入重定向到实测位置。
//
// 相对 base_skin 起始的字段间距来自 SDK/CharacterStackData.hpp：
//   AString model        +0x00  (str/len/cap，共 0x10)
//   PAD(0x10)            +0x10
//   int32   skin         +0x20
//   PAD(0x60)            +0x24
//   int8    gear         +0x84
// ===========================================================================

class CharacterDataStack {
public:
	// SDK 假设的布局（探针的第一优先候选，也是未测出时的默认值）。
	std::vector<CharacterStackData> stack;
	CharacterStackData base_skin;

	// 实测的 base_skin 偏移；未测出时返回 SDK 默认的 0x18。
	[[nodiscard]] static std::uint64_t base_skin_offset() noexcept;

	// 实测偏移是否与 SDK 假设一致。false 表示块内布局与结构体声明不同，
	// 此时 `stack` 这个 std::vector 成员的位置也不可信，禁止 clear()/push()。
	[[nodiscard]] static bool layout_verified() noexcept;

	// ---- 实测偏移推导出的字段地址（全部带可读性校验）----
	[[nodiscard]] std::uintptr_t base_skin_addr() const noexcept;   // &base_skin
	[[nodiscard]] std::uintptr_t skin_addr() const noexcept;        // &base_skin.skin
	[[nodiscard]] std::uintptr_t gear_addr() const noexcept;        // &base_skin.gear

	// ---- 安全读写：地址不可读时读返回 fallback / 写静默丢弃 ----
	[[nodiscard]] std::int32_t get_skin() const noexcept;
	void set_skin(std::int32_t skin) const noexcept;

	[[nodiscard]] std::int8_t get_gear() const noexcept;
	void set_gear(std::int8_t gear) const noexcept;

	// ---- stack(vector) 首个元素的皮肤序号（2026-12-07 新增）----
	//
	// 为什么需要它：真机反馈"死亡重生后外观回到默认皮肤，而菜单仍认为
	// 当前用的是选中的皮肤"。根因是**我们只写了 base_skin，没写 stack 里的
	// 记录**。游戏在重生时会用 stack 维度的记录重建外观，那份记录仍是
	// 开局时的默认值（SIG_DATASTACK_PUSH 在国服 hits=0，push() 从来没
	// 执行过，所以 stack 里永远只有游戏自己装进去的原始条目）。
	//
	// 读写都只在 layout_verified() 为真时进行：此时 AString 在块内 0x18，
	// 说明 `stack` 这个 std::vector 成员的位置与 SDK 声明一致，
	// 其元素（CharacterStackData）的 skin 间距 0x20 才可信。
	//
	// 不可用时：读返回 -1，写静默丢弃，front_matches() 返回 true
	// （true = "不当成漂移"，绝不因为它去阻断或触发下发）。
	[[nodiscard]] bool front_entry_usable() const noexcept;
	[[nodiscard]] std::int32_t get_front_skin() const noexcept;
	bool set_front_skin(std::int32_t skin) const noexcept;
	[[nodiscard]] bool front_matches(std::int32_t skin) const noexcept;

	void update(const bool change) const noexcept;
	void push(const char* model, const std::int32_t skin) const noexcept;
};
