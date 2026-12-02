// verify_dllmain.cpp —— 验证 DllMain 不再擅自启动工作线程 / 不杀宿主进程
//
// 用它 LoadLibrary 本项目的 R3nzSkin.dll，然后观察：
//   1. LoadLibrary 是否立即返回（若 DllMain 起线程跑 Search，会明显卡住）
//   2. 进程是否存活（若 DllMain 起了 DllAttach，线程末尾的 ExitProcess 会杀掉本进程）
//   3. r3nz_sig.log 是否被意外生成（不应生成，因为没进入游戏）
//
// 用法：verify_dllmain.exe <R3nzSkin.dll 路径>

#include <Windows.h>
#include <cstdio>
#include <string>

int wmain(int argc, wchar_t** argv)
{
	if (argc < 2) {
		std::printf("用法: verify_dllmain.exe <R3nzSkin.dll>\n");
		return 2;
	}

	const wchar_t* dll = argv[1];
	std::printf("[1] LoadLibraryW(\"%ls\")\n", dll);

	const auto t0 = ::GetTickCount64();
	const auto h = ::LoadLibraryW(dll);
	const auto ms = ::GetTickCount64() - t0;

	if (!h) {
		std::printf("    [FAIL] LoadLibraryW 失败, Win32=%lu\n", ::GetLastError());
		return 1;
	}
	std::printf("    [ OK ] 返回 0x%p, 耗时 %llu ms\n", (void*)h, (unsigned long long)ms);

	if (ms > 2000) {
		std::printf("    [WARN] 耗时过长，DllMain 可能在做重活\n");
	}

	// 关键检查：DllMain 应当只做了 DisableThreadLibraryCalls 等轻量操作。
	// 若它起了 DllAttach，那个线程会一直跑，并在若干秒后 ExitProcess。
	std::printf("[2] 等待 5 秒，观察进程是否存活（若 DllMain 起了 DllAttach 会被 ExitProcess 杀掉）\n");
	for (int i = 1; i <= 5; ++i) {
		::Sleep(1000);
		std::printf("    %d/5 秒，进程仍存活\n", i);
	}

	// 检查各导出符号是否都在
	std::printf("[3] 检查导出符号\n");
	const char* names[] = { "R3nzSkinHookProc", "R3nzSkinSetWorker", "R3nzSkinStartWorker", "R3nzSkinSetHook" };
	for (const auto* n : names) {
		const auto p = ::GetProcAddress(h, n);
		std::printf("    %-22s %s\n", n, p ? "存在" : "缺失");
	}

	// 检查扫描日志不应被生成
	wchar_t tmp[MAX_PATH]{};
	::GetTempPathW(MAX_PATH, tmp);
	std::wstring log = std::wstring(tmp) + L"r3nz_sig.log";
	const auto attr = ::GetFileAttributesW(log.c_str());
	std::printf("[4] %%TEMP%%\\r3nz_sig.log: %s\n",
		(attr == INVALID_FILE_ATTRIBUTES) ? "不存在（正确，因为没进游戏）" : "存在（异常，说明 Search 跑过了）");

	::FreeLibrary(h);
	std::printf("\n结论: 若上面 5 秒都存活、且日志不存在，说明 DllMain 已不再擅自初始化。\n");
	return 0;
}
