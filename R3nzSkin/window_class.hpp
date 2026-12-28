#pragma once

// 临时隐藏窗口的窗口类名单一定义处。
// 注册、创建、注销三处共用该常量，避免改名时漏改导致 CreateWindowExW 静默失败。

#include <Windows.h>

namespace r3nz_window {

	// 中性、可预测，不含品牌前缀。
	inline constexpr wchar_t kDummyClass[] = L"HidExtDummyWnd";

} // namespace r3nz_window
