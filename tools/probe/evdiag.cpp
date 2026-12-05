// 用命名事件验证 DllMain 是否执行 —— 完全绕开文件系统。
// 这一步能最终区分"DllMain 没跑"与"写文件被拦"。

#include <Windows.h>
#include <cstdio>

int wmain(int argc, wchar_t** argv)
{
	::SetConsoleOutputCP(CP_UTF8);
	if (argc < 2) { std::printf("用法: evdiag.exe <dll>\n"); return 1; }

	const DWORD pid = ::GetCurrentProcessId();
	std::printf("本进程 pid=%lu\n", pid);

	// 装钩前先建事件（HookProc 由本进程自己触发时不会用到，这里只看 DllMain 的）
	wchar_t name[128]{};
	::swprintf_s(name, L"Local\\R3nzProbeAttach_%lu", pid);
	const HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, name);
	if (!ev) { std::printf("[FAIL] CreateEventW 失败, Win32=%lu\n", ::GetLastError()); return 2; }
	std::printf("[ OK ] 已创建事件 %ls, 初始未置位\n", name);

	const HMODULE h = ::LoadLibraryW(argv[1]);
	if (!h) { std::printf("[FAIL] LoadLibraryW 失败, Win32=%lu\n", ::GetLastError()); return 3; }
	std::printf("[ OK ] LoadLibraryW 成功 hmod=0x%p\n", (void*)h);

	// DllMain 是同步执行的，加载返回时它必然已经跑过
	const DWORD w = ::WaitForSingleObject(ev, 500);
	if (w == WAIT_OBJECT_0)
		std::printf("[ OK ] 事件已置位 -> **DllMain 确实执行了**\n");
	else
		std::printf("[FAIL] 事件未置位 (wait=%lu) -> DllMain 未执行\n", w);

	// 再看文件
	wchar_t tmp[MAX_PATH]{};
	::GetTempPathW(MAX_PATH, tmp);
	wchar_t f[MAX_PATH]{};
	::swprintf_s(f, L"%sr3nz_probe_attach_%lu.log", tmp, pid);
	std::printf("文件信号: %ls\n", ::GetFileAttributesW(f) != INVALID_FILE_ATTRIBUTES
		? L"存在" : L"不存在（写文件那条路被拦，属预期）");

	::CloseHandle(ev);
	::FreeLibrary(h);
	return 0;
}
