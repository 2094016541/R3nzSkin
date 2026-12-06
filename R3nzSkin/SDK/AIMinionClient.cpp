#include "AIMinionClient.hpp"

#include <cstdint>

#include "../CheatManager.hpp"

AIBaseCommon* AIMinionClient::getGoldRedirectTarget() const noexcept
{
	// 【2026-12-07 闪退根因修复】偏移为 0 时**必须直接返回 nullptr**。
	//
	// 真机事故：pid=7088 / pid=3044 两局都在 `Hooks::init()` 第一次真正执行后
	// 约 20 秒内闪退，Application 日志无 WER、无异常记录 —— 典型的野调用崩溃。
	//
	// 成因：
	//   [SIG_GOLDREDIRECT] group=runtime optional=1 resolved=0
	// 国服这条特征码从未命中，offsets::functions::GetGoldRedirectTarget 保持初值 0。
	// 而旧代码不做任何判断，直接：
	//     getOwner = reinterpret_cast<Fn>(base + 0)
	//             = base + 0 = PE 头（"MZ" 不是可执行指令）
	//     return getOwner(this);
	// 于是 rip 跳进 IMAGE_DOS_HEADER，立即 0xC0000005。
	//
	// 为什么现在才暴露：小兵换肤整段此前是死代码 —— `render()` 用
	// `player > memory->base` 判"是否在对局中"，真机该判据恒假，init() 从不执行。
	// 修好那条判据后 init() 第一次跑，minion 循环踩到这里，于是
	// "刚修好一个功能"立刻表现为"游戏闪退"。这不是回归，是**暴露**。
	//
	// 规则（与 AIBaseCommon::get_character_data_stack 的既有约定一致）：
	//   · 偏移不可用 -> 返回 nullptr，让调用方走"这一路不可用"的降级分支
	//   · 绝不用 base + 0 当函数地址调用；没有任何合法函数位于模块第 0 字节
	const auto off{ offsets::functions::GetGoldRedirectTarget };
	if (off == 0)
		return nullptr;

	using Fn = AIBaseCommon*(__fastcall*)(std::uintptr_t);
	const auto getOwner{ reinterpret_cast<Fn>(cheatManager.memory->base + off) };
	if (!getOwner)
		return nullptr;

	return getOwner(std::uintptr_t(this));
}
