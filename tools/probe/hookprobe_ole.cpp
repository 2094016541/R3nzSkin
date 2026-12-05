// 变体 D：/MT 静态 CRT，但**显式链接 ole32**（模仿 R3nzSkin.dll 的 OleInitialize 类依赖）。
// 目的：二分"哪个依赖在钩子映射路径上导致失败"。

#include <Windows.h>
#include <objbase.h>
#include <cstdio>

static HHOOK g_hook = nullptr;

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

// 强制引入 ole32 符号，确保它出现在导入表里
extern "C" __declspec(dllexport) HRESULT ForceOleDep()
{
	return ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
}
