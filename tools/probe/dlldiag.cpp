// 最小诊断：LoadLibrary 一个 DLL，看它的 DllMain 是否执行、能否写文件。
// 用来把"钩子不触发"与"DLL 根本没被执行"彻底分开。

#include <Windows.h>
#include <cstdio>

int wmain(int argc, wchar_t** argv)
{
	::SetConsoleOutputCP(CP_UTF8);
	if (argc < 2) { std::printf("用法: dlldiag.exe <dll路径>\n"); return 1; }

	const wchar_t* dll = argv[1];
	std::printf("DLL: %ls\n", dll);

	// 先清掉可能存在的旧 marker
	wchar_t tmp[MAX_PATH]{};
	::GetTempPathW(MAX_PATH, tmp);
	wchar_t m[MAX_PATH]{};
	::swprintf_s(m, L"%sr3nz_probe_attach_%lu.log", tmp, ::GetCurrentProcessId());
	::DeleteFileW(m);
	std::printf("已清除旧 marker: %ls\n", m);

	const HMODULE h = ::LoadLibraryW(dll);
	if (!h) {
		std::printf("[FAIL] LoadLibraryW 失败, Win32=%lu\n", ::GetLastError());
		return 2;
	}
	std::printf("[ OK ] LoadLibraryW 成功, hmod=0x%p\n", (void*)h);

	// 给 DllMain 一点时间（它本应同步执行完）
	::Sleep(300);

	const DWORD attr = ::GetFileAttributesW(m);
	if (attr != INVALID_FILE_ATTRIBUTES) {
		std::printf("[ OK ] marker 存在 -> DllMain 执行过\n");
		HANDLE f = ::CreateFileW(m, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
			nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (f != INVALID_HANDLE_VALUE) {
			char buf[256]{};
			DWORD rd = 0;
			::ReadFile(f, buf, 255, &rd, nullptr);
			std::printf("       内容: %s", buf);
			::CloseHandle(f);
		}
	} else {
		std::printf("[FAIL] marker 不存在 -> DllMain 未执行或写文件失败\n");
	}

	// 检查导出
	const auto p = ::GetProcAddress(h, "ProbeHookProc");
	std::printf("%s ProbeHookProc = 0x%p\n", p ? "[ OK ]" : "[FAIL]", (void*)p);

	::FreeLibrary(h);
	return 0;
}
