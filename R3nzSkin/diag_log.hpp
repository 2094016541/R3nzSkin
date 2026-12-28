#pragma once

// ============================================================================
//  R1（降低封号概率研究）：诊断写盘总开关，默认关闭（静默）。
// ============================================================================
//
//  背景：旧版 heartbeat.hpp / memory.cpp / hid_proxy.cpp 无条件把
//  r3nz_dll.log、r3nz_sig.log、r3nz_proxy_attach_<pid>.log、r3nz_gc_*.txt
//  写进 %TEMP% 与 %LOCALAPPDATA%\Temp，失败时还会回退写到 DLL 所在目录
//  （部署后就是游戏 Game 目录）。这些文件是长期可观测的落地痕迹。
//
//  R1 规则：
//   1. 默认（环境变量未设置或不是精确的 "1"）一律不格式化、不解析路径、
//      不 CreateFileW / _wfopen_s —— 不产生任何新诊断文件。
//   2. 只有用户显式设置环境变量 R3NZSKIN_DIAG_LOG=1 才允许写诊断文件。
//   3. 绝不把"旧日志文件已存在"当作开启信号；旧文件只是历史残留。
//   4. 开启后每个诊断文件只写一个位置（进程 %TEMP% 下）；写失败就放弃，
//      不再回退 %LOCALAPPDATA%\Temp，更不回退 DLL / 游戏目录。
//
//  约束：只用 kernel32（GetEnvironmentVariableW 读 PEB 环境块），
//  不用 CRT 静态初始化、不分配堆，可在 DllMain（加载器锁内）安全调用。
//  回滚：
//   · 只想恢复“默认写日志但保持单一落点、无回退”：把 log_enabled() 改为恒 true；
//   · 想完全回到旧行为（默认三处落盘）：删除三个调用点里的 log_enabled() 门控
//     （heartbeat.hpp::log、memory.cpp::dumpSignatureReport/dumpGameClientProbe、
//     hid_proxy.cpp::hb）并恢复旧的多路径解析。R1 改动只在工作区，未提交，
//     也可用 git diff 核对后整体 checkout 还原。

#include <Windows.h>

namespace r3nz_diag {

	// 显式 opt-in 开关：只有值恰好为 "1" 才开启。
	inline bool log_enabled() noexcept
	{
		wchar_t v[8]{};
		const ::DWORD n{ ::GetEnvironmentVariableW(L"R3NZSKIN_DIAG_LOG", v, 8) };
		return n == 1 && v[0] == L'1';
	}

} // namespace r3nz_diag
