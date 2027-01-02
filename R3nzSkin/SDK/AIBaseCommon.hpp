#pragma once

#include <cstdint>

#include "CharacterDataStack.hpp"
#include "GameObject.hpp"

// 【2026-12-06】显式包含 offsets.hpp。
// 原来这个头文件靠 GameObject.hpp 间接带进来，一旦包含顺序变化就会编译失败
// 或（更糟）读到别的同名符号。这里的 get_character_data_stack() 直接依赖
// offsets::AIBaseCommon::CharacterDataStack，必须自己声明依赖。
#include "../offsets.hpp"

class AIBaseCommon : public GameObject {
public:
	// 【2026-12-06 关键修正】CharacterDataStack 是**内联字段**，不是指针。
	//
	// 依据：SIG_PLAYER 命中的国服指令序列
	//     48 8B 3D <disp32>   mov  rdi,[rip+disp32]   ; rdi = 全局玩家对象
	//     48 85 FF            test rdi,rdi
	//     74 15               je   +0x15
	//     48 81 C7 <imm32>    add  rdi,imm32          ; rdi = &CharacterDataStack
	// 游戏自己就在算 `玩家对象 + imm32`。所以那个 imm32（真机 = 0x1C0）就是
	// 字段偏移，块地址 = this + imm32。
	//
	// 教训：之前四轮探针在 player+off 处取**内容**再当指针解引用，多跳了一层，
	// 导致 2081 个候选全部 shaped=0。这不是"偏移找得不够远"，是模型错了。
	//
	// 【2026-12-05 崩溃事故】这里的偏移必须当字段偏移用，所以要落在对象内。
	// SIG_CHARDATASTACK 命中的是 `lea r8,[rbp+0x3648]`（栈上局部变量），
	// 曾被当成 RVA 算出绝对地址 0x1402D0F1A。超出合理范围一律返回 nullptr。
	//
	// 【2026-12-06】禁止把返回值当"一定非空"用。调用方必须判空 ——
	// 这条约定现在由 28 处调用点遵守，新代码也必须遵守。
	[[nodiscard]] CharacterDataStack* get_character_data_stack() const noexcept
	{
		const auto off{ offsets::AIBaseCommon::CharacterDataStack };
		if (off == 0 || off >= kMaxFieldOffset)
			return nullptr;
		return reinterpret_cast<CharacterDataStack*>(std::uintptr_t(this) + off);
	}

	// 偏移是否可用于解引用。调用方在整段逻辑前用它做一次总开关判断。
	[[nodiscard]] static bool stack_offset_usable() noexcept
	{
		const auto off{ offsets::AIBaseCommon::CharacterDataStack };
		return off != 0 && off < kMaxFieldOffset;
	}

	// 【2026-12-06 命名修正】model 的 AString 在块内的实测偏移。
	//
	// 原名 base_skin_offset()，含义有歧义：它返回的是 base_skin.model 这个
	// AString 的偏移，**不是** base_skin 的起始偏移。SDK 布局下 model 是
	// base_skin 的第一个成员（偏移 0），两者数值恰好相同，所以 0x18 时混用
	// 无害；但真机实测 0x88 时，"把 0x88 当 base_skin 起点再 +0x20 写 skin"
	// 会写到 model 的 len/cap 上 —— 静默破坏，且无任何报错。
	//
	// 需要 base_skin 起始或 skin 字段的地方，都不能由这个值推导。
	[[nodiscard]] static std::uint64_t model_a_string_offset() noexcept;

	// 旧名保留（语义等同 model_a_string_offset()），避免一次性改动过多调用点。
	[[nodiscard]] static std::uint64_t base_skin_offset() noexcept;

	// 按实测偏移读出模型名字符串。
	//
	// 为什么需要它：热键路径原来写 stack->base_skin.model.str，走的是未经
	// 证实的结构体布局。布局不对时每次按键都在 SEH 内触发一次访问冲突 ——
	// 异常分发本身就要几十微秒，连按几次就是肉眼可见的卡顿，最终可能把
	// ImGui 帧状态搞坏导致闪退。
	//
	// 现在：读不到就返回 nullptr，不需要靠异常兜底。
	[[nodiscard]] const char* get_model_str() const noexcept;

	// 【2026-12-06 防复发】偏移不可用时的原因归类，供界面与日志区分
	// "还没测出来" 与 "测出来是错的"。
	enum class stack_offset_state {
		ok,             // 在合理范围内
		unresolved,     // 0 = 特征码没命中
		out_of_range,   // 命中但不是字段偏移（栈 lea / 绝对地址）
	};

	[[nodiscard]] static stack_offset_state offset_state() noexcept
	{
		const auto off{ offsets::AIBaseCommon::CharacterDataStack };
		if (off == 0)
			return stack_offset_state::unresolved;
		if (off >= kMaxFieldOffset)
			return stack_offset_state::out_of_range;
		return stack_offset_state::ok;
	}

private:
	// 【2026-12-10 v1.1.1 调整】0x4000 -> 0x6000 (16 KiB -> 24 KiB)
	//
	// 原来的理由写的是"任何游戏对象字段都不会超过 16 KiB"，但真机实测
	// CharacterDataStack 已经在 0x3648 (13,896)，距离 0x4000 只剩 2,488 字节。
	// 余量过小：16.24 这类大版本更新只要把字段整体后移几 KB，探针的 Phase 3
	// 全窗口扫描就会越界，而失败日志只会说"没有找到模型名"，
	// **看不出真正原因是"超出了扫描上限"** —— 这正是最难排查的一类失败。
	//
	// 改成 0x6000 的取舍：
	//   · 单次扫描最多多扫 8 KiB / 8 = 1024 个候选，逐个只做 VirtualQuery +
	//     结构校验，实测开销可忽略（真正昂贵的是 list_probe 的 9.8 万槽位）
	//   · 上限放宽后，结构自洽校验本身仍是强约束（vector 三指针 + AString
	//     长度自洽 + 模型名必须命中皮肤表），放宽范围不会显著提高误报
	//   · 探针失败日志现在会打印 exhausted 标志（见 stack_probe.cpp），
	//     若真的撞到上限会明确记录，不会再静默
	//
	// 仍然保留一个上限，不能无限扫：对象字段再大也不会超过这个数量级，
	// 超出的候选一律视为"解析到的不是字段偏移"（栈 lea / 绝对地址）。
	static constexpr std::uint64_t kMaxFieldOffset{ 0x6000 };

public:
	// 供 memory.cpp 的实证校验与探针共用同一上限，避免两处写不同的魔数。
	static constexpr std::uint64_t max_field_offset() noexcept { return kMaxFieldOffset; }

	// force_rebuild（2027-01-02 issue #6）：跳过幂等短路，无条件走完整
	// 写入 + update(true) 重建。用途：漂移看护"快速下发"之后的确计步 ——
	// 若早期下发撞上游戏自己的重生/变身重建，模型可能停在半成品状态，
	// 而此时皮肤字段已是目标值，正常路径的幂等短路会拒绝重写，透明模型
	// 就永远无人修复。force=true 由看护在确认时刻调用一次，把外观干净地
	// 重建出来；普通调用点（GUI/热键/init）不传，行为与原来逐字节一致。
	void change_skin(const char* model, const std::int32_t skin,
		bool force_rebuild = false) noexcept;
private:
	bool checkSpecialSkins(const char* model, const std::int32_t skin) noexcept;
};
