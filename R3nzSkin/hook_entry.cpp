// R3nzSkin 的 SetWindowsHookEx 入口
//
// 注入器用 SetWindowsHookExW(WH_GETMESSAGE, R3nzSkinHookProc, hmod, tid)
// 把这个 DLL 映射进游戏进程。系统会在目标线程下一次取消息时调用本函数。
//
// 职责：
//   1. 首次被调用时启动工作线程（不能在这里做重活，否则阻塞目标线程的消息泵）
//   2. 责任链必须调 CallNextHookEx，否则游戏的消息循环会异常
//   3. 工作线程完成初始化后置位命名事件，供注入器判定"真的成功"

#include <Windows.h>
#include <atomic>

// 与注入器约定
static const wchar_t* kReadyEventName = L"R3nzSkin_Ready_v1";

namespace {
	std::atomic<bool> g_started{ false };
	HHOOK g_hook{ nullptr };
	HMODULE g_self{ nullptr };
}

// 由 R3nzSkin.cpp 提供。必须与定义一致使用 C 链接，否则链接器找不到。
extern "C" __declspec(dllexport) void __cdecl R3nzSkinStartWorker();

// 置位"初始化完成"事件
void R3nzSkinSignalReady()
{
	const auto ev{ ::CreateEventW(nullptr, TRUE, FALSE, kReadyEventName) };
	if (ev) {
		::SetEvent(ev);
		::CloseHandle(ev);
	}
}

extern "C" __declspec(dllexport) LRESULT CALLBACK
R3nzSkinHookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
	// 首次调用：起工作线程。只做一次，且立即返回，不阻塞消息泵。
	// 不判断 nCode —— 即使 nCode < 0 也说明 DLL 已在目标进程内被调用，
	// 这正是我们需要的信号（初始化与消息内容无关）。
	{
		bool expected{ false };
		if (g_started.compare_exchange_strong(expected, true)) {
			R3nzSkinStartWorker();
		}
	}

	// 责任链：必须转发，否则目标线程的消息处理会断
	return ::CallNextHookEx(g_hook, nCode, wParam, lParam);
}

// 供 DLL 内部记录自身的 hook 句柄（若需要主动卸载）
extern "C" __declspec(dllexport) void R3nzSkinSetHook(HHOOK h)
{
	g_hook = h;
}
