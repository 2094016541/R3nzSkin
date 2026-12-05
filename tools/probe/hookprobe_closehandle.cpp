// 变体 E：精确复现 R3nzSkin.cpp 的 DllMain —— 对 hModule 调 CloseHandle。
// 如果这导致 attach 事件不来，即坐实根因。

#include <Windows.h>
#include <cstdio>

static HHOOK g_hook = nullptr;

static void signal_event(const wchar_t* prefix)
{
	wchar_t name[128]{};
	::swprintf_s(name, 128, L"Local\\%ls_%lu", prefix, ::GetCurrentProcessId());
	const HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, name);
	if (ev) { ::SetEvent(ev); ::CloseHandle(ev); }
}

extern "C" __declspec(dllexport) LRESULT CALLBACK
ProbeHookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
	signal_event(L"R3nzProbeHooked");
	return ::CallNextHookEx(g_hook, nCode, wParam, lParam);
}

__declspec(safebuffers) BOOL APIENTRY DllMain(const HMODULE hModule, const DWORD reason, LPVOID)
{
	DisableThreadLibraryCalls(hModule);
	if (reason != DLL_PROCESS_ATTACH)
		return FALSE;

	// 先置事件，再复现争议行：对模块句柄调用 CloseHandle
	signal_event(L"R3nzProbeAttach");
	::CloseHandle(hModule);   // <-- 复现 R3nzSkin.cpp:129
	return TRUE;
}
