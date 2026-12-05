// R3nzSkin 的 SetWindowsHookEx 入口
//
// 注入器用 SetWindowsHookExW(WH_GETMESSAGE / WH_CALLWNDPROC, R3nzSkinHookProc, hmod, tid)
// 把这个 DLL 映射进游戏进程。系统在目标线程处理消息时调用本函数。
//
// 【关键约束】本函数运行在**游戏线程**上，且是钩子链的一环。
//   1. 它会在系统内部调用（KiUserCallbackDispatcher 之后），
//      若这里触发 SEH、CRT 初始化、或任何可能抛异常的 C++ 构造，
//      会直接打断目标线程的消息处理 —— 实测表现为后续 SendMessage 全部超时。
//   2. 因此这里只做三件最小心的事：
//        比较并交换一个标志、SetEvent 一个内核事件、起一个线程。
//      全部用 Win32 裸 API，不用 std::atomic、不用 std::string、不用任何
//      需要 CRT 参与的类型。
//   3. 重活（扫描、挂钩、ImGui）全部交给工作线程，绝不在钩子里做。

#include <Windows.h>

#include "heartbeat.hpp"

// 与注入器约定的两个事件：
//   Hooked_v2 —— HookProc 首次被调用，证明 DLL 确实已进入游戏进程
//   Ready_v1  —— 初始化全部完成（含特征码扫描、挂钩安装）
static const wchar_t* const kHookedEventName = L"R3nzSkin_Hooked_v2";
static const wchar_t* const kReadyEventName = L"R3nzSkin_Ready_v1";

// 用 volatile LONG + InterlockedCompareExchange 代替 std::atomic：
// 后者在 MSVC 下是模板类，某些内联展开会引入 CRT 依赖。
static volatile LONG g_started = 0;
static HHOOK g_hook = nullptr;

// 由 R3nzSkin.cpp 提供。必须与定义一致使用 C 链接，否则链接器找不到。
extern "C" __declspec(dllexport) void __cdecl R3nzSkinStartWorker();

// 置位事件。只用 kernel32，不引入任何 C++ 运行时。
static void signal_event(const wchar_t* name)
{
	const HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, name);
	if (ev) {
		::SetEvent(ev);
		::CloseHandle(ev);
	}
}

// 置位"初始化完成"事件
extern "C" __declspec(dllexport) void __cdecl R3nzSkinSignalReady()
{
	r3nz_hb::log("SignalReady");
	signal_event(kReadyEventName);
}

extern "C" __declspec(dllexport) LRESULT CALLBACK
R3nzSkinHookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
	// 【2026-12-04】心跳：证明 HookProc 确实被系统调用了。
	// 这是区分"钩子没回调"与"DLL 没映射"的唯一进程内证据。
	// 只在首次调用时写，避免钩子高频调用把磁盘写满。
	if (::InterlockedCompareExchange(&g_started, 1, 0) == 0) {
		r3nz_hb::log("HookProc first call");
		// 顺序很重要：先通知，再起线程。
		// 若起线程失败，注入器至少知道"DLL 进来了"。
		signal_event(kHookedEventName);
		R3nzSkinStartWorker();
	}

	// 责任链：必须转发，否则目标线程的消息处理会断。
	return ::CallNextHookEx(g_hook, nCode, wParam, lParam);
}

// 供 DLL 内部记录自身的 hook 句柄（若需要主动卸载）
extern "C" __declspec(dllexport) void __cdecl R3nzSkinSetHook(HHOOK h)
{
	g_hook = h;
}
