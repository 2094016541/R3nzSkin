// 对照用：故意让它依赖 MSVCP140.dll，复现 _run5 的依赖特征。
//
// 目的：单变量证伪"依赖 CRT 动态库导致映射卡死"这个假设。
//   hookprobe.dll      -> 仅 USER32 + KERNEL32        -> 实测 attach=NO 但 pump 5/5
//   hookprobe_crt.dll  -> 加 MSVCP140 + VCRUNTIME140  -> 若变成 pump 1/5，即坐实
//
// 用 /MD 编译（动态 CRT）即可自动引入这些依赖。

#include <Windows.h>
#include <string>
#include <vector>
#include <cstdio>

static HHOOK g_hook = nullptr;

static void write_marker(const wchar_t* prefix, const char* line)
{
	wchar_t dir[MAX_PATH];
	DWORD n = ::GetTempPathW(MAX_PATH, dir);
	if (n == 0 || n >= MAX_PATH)
		return;

	wchar_t path[MAX_PATH];
	int i = 0;
	for (const wchar_t* p = dir; *p && i < MAX_PATH - 40; ++p)
		path[i++] = *p;
	for (const wchar_t* p = prefix; *p && i < MAX_PATH - 40; ++p)
		path[i++] = *p;
	path[i++] = L'_';

	DWORD pid = ::GetCurrentProcessId();
	wchar_t digits[16];
	int d = 0;
	do { digits[d++] = static_cast<wchar_t>(L'0' + (pid % 10u)); pid /= 10u; } while (pid);
	while (d)
		path[i++] = digits[--d];

	for (const wchar_t* p = L".log"; *p; ++p)
		path[i++] = *p;
	path[i] = 0;

	const HANDLE f = ::CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (f == INVALID_HANDLE_VALUE)
		return;

	DWORD written = 0;
	::WriteFile(f, line, static_cast<DWORD>(lstrlenA(line)), &written, nullptr);
	::CloseHandle(f);
}

// 这个函数存在的唯一目的：引入 CRT 与 C++ 标准库依赖，模拟 _run5 的导入表。
extern "C" __declspec(dllexport) void __cdecl ForceCRTDeps()
{
	std::vector<std::string> v;
	v.push_back("crt-dep-probe");
	std::printf("%s %zu\n", v[0].c_str(), v.size());
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved)
{
	(void)reserved;
	if (reason == DLL_PROCESS_ATTACH) {
		::DisableThreadLibraryCalls(hModule);
		write_marker(L"r3nz_probe_attach", "DllMain ATTACH reached (crt variant)\r\n");
	}
	return TRUE;
}

extern "C" __declspec(dllexport) LRESULT CALLBACK
ProbeHookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
	write_marker(L"r3nz_probe_hooked", "HookProc invoked (crt variant)\r\n");
	return ::CallNextHookEx(g_hook, nCode, wParam, lParam);
}
