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
	// 【2026-12-05 崩溃修复】这里的偏移必须当**字段偏移**用，所以必须落在对象内。
	//
	// 事故：SIG_CHARDATASTACK 那条码命中的是 `lea r8,[rbp+0x3648]` 一条**栈上局部
	// 变量**的 lea。memory.cpp 把它当 RVA 处理（该条目 sub_base=false），于是
	// offsets::AIBaseCommon::CharacterDataStack 得到 0x1402D0F1A —— 一个**绝对地址**。
	// 旧实现无条件执行 this + 该值，得到 player+5.4GB 的野指针；真机按 Insert 后
	// 每帧一次访问冲突，表现为明显卡顿，随后把 ImGui 帧状态搞坏 -> 游戏闪退重连。
	//
	// 现在：偏移超出合理字段范围就返回 nullptr，由调用方判空放弃。
	// 换肤不生效可以接受，踩野指针崩游戏不可接受。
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

	// 【2026-12-06 关键】按**实测**偏移读出模型名指针。
	//
	// 为什么需要它：SDK/CharacterDataStack.hpp 的结构体假设 base_skin.model
	// 位于 stack+0x18。真机三次探测（125 / 2081 / imm=0x1C0）全部失败，
	// 说明国服的这个布局与假设不同。新版探针会在 block 内就地找到模型名，
	// 并把真实偏移记进 cheatManager.memory->modelStrOffsetProbe。
	//
	// 实现放在 .cpp：它需要 __try/__except，而 SEH 不适合写在头文件的内联
	// 函数里（需要 Windows.h，且不同 TU 的编译选项可能不同）。
	[[nodiscard]] const char* get_model_str() const noexcept;

	// 实测的 model.str 在 block 内的偏移；未测出时用结构体默认的 0x18。
	[[nodiscard]] static std::uint64_t model_str_offset() noexcept;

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
	// 0x1000 = 4 KiB。任何游戏对象字段都不可能落在这个范围之外；
	// 一旦超出，说明特征码命中的不是字段偏移（栈 lea / 代码地址 / 未解析）。
	static constexpr std::uint64_t kMaxFieldOffset{ 0x1000 };

public:

	void change_skin(const char* model, const std::int32_t skin) noexcept;
private:
	bool checkSpecialSkins(const char* model, const std::int32_t skin) noexcept;
};
