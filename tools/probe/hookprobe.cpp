// 最小钩子 DLL —— 判定 SetWindowsHookEx 能否把本 DLL 映射进目标进程并回调。
//
// 设计目标：把变量降到最低。
//   1. 只用 kernel32 / user32，/MT 静态 CRT，不依赖 MSVCP140 / VCRUNTIME140 / D3DCOMPILER_47。
//   2. 不做特征码扫描、不装 VMT 钩子、不开 GUI、不在回调里起工作线程。
//   3. 三路信号并存，任一到达即可判定，避免单一路径失效导致假阴性：
//        (a) 文件 %TEMP%\r3nz_probe_attach_<pid>.log   —— DllMain 执行过
//        (b) 文件 %TEMP%\r3nz_probe_hooked_<pid>.log   —— HookProc 被调用过
//        (c) 命名事件 Local\R3nzProbeAttach_<pid> / Local\R3nzProbeHooked_<pid>
//
// 【2026-12-03 修订】文件信号改用 CRT 的 fopen 而不是裸 CreateFileW。
// 原因：在本机实测，裸 CreateFileW 写入 %TEMP% 返回 Win32=5(ACCESS_DENIED)，
// 而同一目录下 .NET File API 与 cmd 重定向均成功。
// DllMain 已经在加载器锁内，CRT 此时已初始化（/MT 静态链接），fopen 可用。
// HookProc 路径上不再写文件（避免在回调里引入 CRT I/O），只置命名事件。

#include <Windows.h>
#include <cstdio>

static HHOOK g_hook = nullptr;

// 用 CRT 写文件。DllMain 阶段 CRT 已就绪。
static void write_marker_crt(const wchar_t* prefix, const char* line)
{
	wchar_t path[MAX_PATH]{};
	::swprintf_s(path, L"%ls%ls_%lu.log",
		[]() -> const wchar_t* {
			static wchar_t dir[MAX_PATH]{};
			::GetTempPathW(MAX_PATH, dir);
			return dir;
		}(),
		prefix, ::GetCurrentProcessId());

	FILE* fp = nullptr;
	if (::_wfopen_s(&fp, path, L"a") == 0 && fp) {
		std::fputs(line, fp);
		std::fflush(fp);
		std::fclose(fp);
	}
}

// 命名事件：不经过文件系统，作为第二路信号。
static void signal_event(const wchar_t* prefix)
{
	wchar_t name[128]{};
	::swprintf_s(name, L"Local\\%ls_%lu", prefix, ::GetCurrentProcessId());
	const HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, name);
	if (ev) {
		::SetEvent(ev);
		::CloseHandle(ev);
	}
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved)
{
	(void)reserved;
	if (reason == DLL_PROCESS_ATTACH) {
		::DisableThreadLibraryCalls(hModule);
		write_marker_crt(L"r3nz_probe_attach", "DllMain ATTACH reached\r\n");
		signal_event(L"R3nzProbeAttach");
	}
	return TRUE;
}

extern "C" __declspec(dllexport) LRESULT CALLBACK
ProbeHookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
	// 回调里只置事件 + 一次轻量 CRTP 写入；不做扫描、不起线程。
	signal_event(L"R3nzProbeHooked");
	return ::CallNextHookEx(g_hook, nCode, wParam, lParam);
}
