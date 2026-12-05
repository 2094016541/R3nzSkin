// 变体 C：/MT 静态 CRT + 一个 C++ 全局对象（带构造/析构）。
// 目的：检验"存在 C++ 全局对象 -> 产生 .CRT$XCU 初始化段 + TLS ->
//       在钩子映射路径上初始化时卡住"这个假设。
//
// 与 hookprobe.dll 的唯一差异：多了一个带非平凡构造函数的全局对象。

#include <Windows.h>
#include <cstdio>

static HHOOK g_hook = nullptr;

// 带构造函数的全局对象。C++ 静态初始化会产生 .CRT$XCU 条目，
// 由 CRT 的 _initterm 在 DllMain 之前/期间调用。
struct GlobalInit
{
	GlobalInit() { value = 0x5A5A; }
	~GlobalInit() { value = 0; }
	unsigned value;
};
static GlobalInit g_globalInit;

static void signal_event(const wchar_t* prefix)
{
	wchar_t name[128]{};
	::swprintf_s(name, L"Local\\%ls_%lu", prefix, ::GetCurrentProcessId());
	const HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, name);
	if (ev) { ::SetEvent(ev); ::CloseHandle(ev); }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH) {
		::DisableThreadLibraryCalls(hModule);
		if (g_globalInit.value == 0x5A5A)
			signal_event(L"R3nzProbeAttach");
	}
	return TRUE;
}

extern "C" __declspec(dllexport) LRESULT CALLBACK
ProbeHookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
	signal_event(L"R3nzProbeHooked");
	return ::CallNextHookEx(g_hook, nCode, wParam, lParam);
}
