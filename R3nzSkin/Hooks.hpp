#pragma once

#include <Windows.h>
#include <atomic>
#include <mutex>

// 注：原 change_skins(std::once_flag) 已随 2026-12-04 的 forceApply 修复一并移除。
// 皮肤下发不再"全进程只做一次"，而是由 requestForceApply() 显式驱动。
inline WNDPROC originalWndProc;

class Hooks {
public:
	void init() noexcept;
	void install() noexcept;
	void uninstall() noexcept;

	// M4: 请求在下一帧强制重新下发皮肤。
	// **调用点**：GUI.cpp 里每个会改变皮肤选择的 Combo / 按钮，以及
	// Hooks.cpp 的快捷换肤键（2026-12-04 补齐）。
	// 平时不下发，避免每帧重复写入同一批对象。
	void requestForceApply() noexcept { forceApply.store(true, std::memory_order_relaxed); }

	// 只读探测：是否有待处理的下发请求。**不消费**。
	// Hooks::render() 用它决定这一帧要不要进 init()；
	// 真正的消费发生在 init() 内部，保证"谁需要、谁消费"，避免两次 exchange 互相吞掉标志。
	[[nodiscard]] bool hasPendingForceApply() const noexcept
	{
		return forceApply.load(std::memory_order_relaxed);
	}

	// 取出并清除强制下发标志。返回 true 表示本帧应重新下发。
	// 只应在 init() 内部调用。
	[[nodiscard]] bool consumeForceApply() noexcept
	{
		return forceApply.exchange(false, std::memory_order_relaxed);
	}

private:
	std::atomic<bool> forceApply{ true };  // 首帧必须下发一次
};
