#pragma once

// ============================================================================
//  配置目录 / 文件名，以及写盘行为的开关常量 —— 单一定义处。
// ============================================================================
//
//  路径本身是历史的固定值（不提供运行期改名）：
//      %USERPROFILE%\Documents\R3nzSkin\R3nzSkin64
//  目录名与文件名只在本文件出现，Config.cpp 引用这一组常量，避免改一半造成
//  "新名字写进去、旧名字读不到"的静默失效。
//
//  本文件另外承载写盘相关的两个开关：
//    · R3NZSKIN_CONFIG_ATOMIC_WRITE   原子写（临时文件 + MoveFileExW 替换）
//    · R3NZSKIN_CONFIG_WRITE_THROTTLE 无变更写跳过（判定见 config_write_throttle.hpp）
//  两者都是"默认开启、置 0/false/n 关闭"的运行时回滚开关，不需要重建 DLL。
//
//  设计约束：
//   1. 只用 kernel32（GetEnvironmentVariableW）；init() 在工作线程调用，
//      不在 DllMain 加载器锁内，但仍避免 CRT 静态初始化与堆分配。
//   2. 不做字符串加密/拼接混淆。
// ============================================================================

#include <Windows.h>

namespace r3nz_config_path {

	// 配置目录（Documents / R3nzSkin）与文件名。
	inline constexpr wchar_t kDirName[] = L"R3nzSkin";
	inline constexpr wchar_t kFileName[] = L"R3nzSkin64";

	// ---- 写盘原子性开关（R10(b)） ----
	// 默认开启（临时文件 + MoveFileExW 原子替换）。
	// 显式置 0/false/n 时回到直写路径
	// （ofstream 打开最终文件 = 打开即截断，崩溃/强杀可能留下 0 字节或半截 JSON）。
	inline constexpr wchar_t kEnvAtomicWrite[] = L"R3NZSKIN_CONFIG_ATOMIC_WRITE";

	// 原子写的临时文件后缀：与目标同目录，保证同卷（MoveFileExW 走 rename 而非 copy）。
	// 例：Documents\R3nzSkin\R3nzSkin64 -> Documents\R3nzSkin\R3nzSkin64.tmp
	inline constexpr wchar_t kTempFileSuffix[] = L".tmp";

	// ---- 写盘 dirty 判定开关（R10(a)）----
	// 默认开启。判定"这次写会不会产生与磁盘上完全相同的字节"，会则跳过。
	// 置 0/false/n 回到"每次 save() 都写"的行为（运行时回滚）。
	// 判定逻辑在 config_write_throttle.hpp（单一定义处）。
	inline constexpr wchar_t kEnvWriteThrottle[] = L"R3NZSKIN_CONFIG_WRITE_THROTTLE";

	// ---- R11：就绪事件（命名内核对象）按需创建 ----
	// 默认不创建该事件：只在显式设置 R3NZSKIN_READY_EVENT=1 时由
	// R3nzSkinSignalReady() 创建并置位 HidExt_Ready_v1（见 named_objects.hpp）。
	// 仅供外部探针/自动化等待就绪，与 R1 的诊断日志开关相互独立。
	inline constexpr wchar_t kEnvReadyEvent[] = L"R3NZSKIN_READY_EVENT";

	// 读一个"默认关闭"的开关：只认 1/true/y/yes（不区分大小写），其余（含未设置）为 false。
	inline bool env_flag_set(const wchar_t* name) noexcept
	{
		if (!name) return false;
		wchar_t buf[8]{};
		const DWORD n = ::GetEnvironmentVariableW(name, buf, 8);
		if (n == 0 || n >= 8) return false;
		const wchar_t c = buf[0];
		return c == L'1' || c == L't' || c == L'T' || c == L'y' || c == L'Y';
	}

	// 读一个"默认开启"的开关：
	//   变量未设置            -> true   （默认走原子写）
	//   设为 0/f/false/n/no   -> false  （回旧直写路径，运行时回滚）
	//   设为其他任何值        -> true   （保守：写错值不静默改变行为）
	inline bool env_flag_default_on(const wchar_t* name) noexcept
	{
		if (!name) return true;
		wchar_t buf[8]{};
		const DWORD n = ::GetEnvironmentVariableW(name, buf, 8);
		if (n == 0 || n >= 8) return true;
		const wchar_t c = buf[0];
		if (c == L'0' || c == L'f' || c == L'F' || c == L'n' || c == L'N') return false;
		return true;
	}

} // namespace r3nz_config_path
