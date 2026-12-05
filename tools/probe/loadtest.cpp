#include <Windows.h>
#include <cstdio>
int wmain(int argc, wchar_t** argv)
{
	::SetConsoleOutputCP(CP_UTF8);
	if (argc < 2) return 1;
	std::printf("开始 LoadLibraryW(%ls)\n", argv[1]);
	std::fflush(stdout);
	DWORD t0 = ::GetTickCount();
	const HMODULE h = ::LoadLibraryW(argv[1]);
	DWORD dt = ::GetTickCount() - t0;
	if (!h) { std::printf("[FAIL] 失败 Win32=%lu, 耗时 %lu ms\n", ::GetLastError(), dt); return 2; }
	std::printf("[ OK ] 加载成功 hmod=0x%p, 耗时 %lu ms\n", (void*)h, dt);
	std::fflush(stdout);
	return 0;
}
