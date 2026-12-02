#pragma once

#include <Windows.h>
#include <atomic>
#include <mutex>

inline std::once_flag change_skins;
inline WNDPROC originalWndProc;

class Hooks {
public:
	void init() noexcept;
	void install() noexcept;
	void uninstall() noexcept;

	// M4: 请求在下一帧强制重新下发皮肤（用户切换选择时调用）。
	// 平时不下发，避免每帧重复写入同一批对象。
	void requestForceApply() noexcept { forceApply.store(true, std::memory_order_relaxed); }

	// 取出并清除强制下发标志。返回 true 表示本帧应执行 init()。
	[[nodiscard]] bool consumeForceApply() noexcept
	{
		return forceApply.exchange(false, std::memory_order_relaxed);
	}

private:
	std::atomic<bool> forceApply{ true };  // 首帧必须下发一次
};
