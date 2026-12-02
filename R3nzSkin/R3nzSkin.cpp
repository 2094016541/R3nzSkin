#pragma warning(disable : 6387 4715)

#include <Windows.h>
#include <clocale>
#include <chrono>
#include <thread>

#include "CheatManager.hpp"

#include "Config.hpp"
#include "Hooks.hpp"
#include "Memory.hpp"

#include "SDK/GameState.hpp"

// 由 hook_entry.cpp 提供（C 链接）
extern "C" __declspec(dllimport) void __cdecl R3nzSkinSignalReady();

bool WINAPI HideThread(const HANDLE hThread) noexcept
{
	__try {
		using FnSetInformationThread = NTSTATUS(NTAPI*)(HANDLE ThreadHandle, UINT ThreadInformationClass, PVOID ThreadInformation, ULONG ThreadInformationLength);
		const auto NtSetInformationThread{ reinterpret_cast<FnSetInformationThread>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtSetInformationThread")) };

		if (!NtSetInformationThread)
			return false;

		if (const auto status{ NtSetInformationThread(hThread, 0x11u, nullptr, 0ul) }; status == 0x00000000)
			return true;
	} __except (TRUE) {
		return false;
	}
	return false;
}

__declspec(safebuffers) static void WINAPI DllAttach([[maybe_unused]] LPVOID lp) noexcept
{
	using namespace std::chrono_literals;

	// locale 在这里设置，不在 DllMain：
	// DllMain 处于加载器锁内，setlocale 要拿 CRT locale 锁，容易死锁。
	// 工作线程已经脱离了加载器锁，可以安全调用。
	std::setlocale(LC_ALL, ".utf8");

	cheatManager.start();
	if (HideThread(::GetCurrentThread()))
		cheatManager.logger->addLog("Thread Hidden!\n");

	cheatManager.memory->Search(true);
	while (true) {
		std::this_thread::sleep_for(1s);
		
		if (!cheatManager.memory->client)
			cheatManager.memory->Search(true);
		else if (cheatManager.memory->client->game_state == GGameState_s::Running)
			break;
	}
	cheatManager.logger->addLog("GameClient found!\n");
	
	std::this_thread::sleep_for(500ms);
	cheatManager.memory->Search(false);
	cheatManager.logger->addLog("All offsets found!\n");

	// P4：把进程内扫描结果导出到磁盘，供离线分析。
	// 这是"外部读不到内存"之后唯一能拿到特征码命中情况的手段。
	cheatManager.memory->dumpSignatureReport();
	cheatManager.logger->addLog("Signature report written!\n");

	std::this_thread::sleep_for(500ms);

	cheatManager.config->init();
	cheatManager.config->load();
	cheatManager.logger->addLog("CFG loaded!\n");
	
	cheatManager.hooks->install();

	// 握手：告诉注入器"初始化完成"，而不是仅"挂钩成功"
	R3nzSkinSignalReady();
		
	while (cheatManager.cheatState)
		std::this_thread::sleep_for(250ms);

	::ExitProcess(0u);
}

// 本 DLL 被加载时处于哪种场景：
//   1) 注入器为了拿到 hmod 而 LoadLibrary 到它自己进程 —— 只取句柄，不能初始化
//   2) 被 SetWindowsHookEx 映射进游戏进程，由 R3nzSkinHookProc 首次调用触发
//
// 若在场景 1 也启动 DllAttach，那个线程会在注入器进程里跑 Search()，
// 找不到 game_state 就无限重试，最后 ExitProcess 把注入器自己杀掉。
// 因此 DllMain 不再启动任何线程，初始化只由 R3nzSkinStartWorker 发起。

// 供 hook_entry.cpp 调用：由 SetWindowsHookEx 回调首次触发时起工作线程。
// 必须是 C 链接且导出，否则 GetProcAddress 找不到。
//
// 用 CreateThread 而不是 _beginthreadex：
//   本函数运行在游戏线程的钩子回调里。_beginthreadex 会触碰 CRT 的
//   线程局部存储与初始化表，属于"在加载器锁/回调上下文里做重活"，
//   实测会让目标线程的消息处理卡住。CreateThread 只走 kernel32。
//   工作线程内部再按需使用 C++ 运行时即可（那时已脱离回调上下文）。
extern "C" __declspec(dllexport) void __cdecl R3nzSkinStartWorker()
{
	const HANDLE th = ::CreateThread(
		nullptr, 0u,
		reinterpret_cast<LPTHREAD_START_ROUTINE>(DllAttach),
		nullptr, 0u, nullptr);
	if (th)
		::CloseHandle(th);
}

__declspec(safebuffers) BOOL APIENTRY DllMain(const HMODULE hModule, const DWORD reason, [[maybe_unused]] LPVOID reserved)
{
	DisableThreadLibraryCalls(hModule);

	if (reason != DLL_PROCESS_ATTACH)
		return FALSE;

	// DllMain 处于加载器锁内，只能做最轻的事。
	//
	// 已移除 std::setlocale(LC_ALL, ".utf8")：
	//   它要拿 CRT 的 locale 锁，而 CRT 初始化本身在加载器锁内，
	//   在钩子映射路径上调用会显著延长持锁时间，甚至死锁。
	//   实测表现就是装钩子后目标线程的 SendMessage 全部超时。
	//   locale 改到工作线程（DllAttach）里设置。
	//
	// 同样不在此处起线程：初始化由 R3nzSkinHookProc 首次被调用时
	// 经 R3nzSkinStartWorker 发起。
	::CloseHandle(hModule);
	return TRUE;
}
