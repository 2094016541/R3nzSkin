// 针对 R3nzSkin.dll 的真实判定工具。
//
// 为什么需要它：
//   R3nzSkin.dll 不发 Local\R3nzProbeAttach_* / R3nzProbeHooked_*，
//   它只发 R3nzSkin_Hooked_v2 / 就绪事件（见 hook_entry.cpp:21-22）。
//   R4 起就绪事件已改名为 HidExt_Ready_v1，本文件引用
//   R3nzSkin/named_objects.hpp 的常量而不是硬编码旧名。
//   用通用探针测它时 attach/hooked 必然 NO，那是测量错误，不是 DLL 问题。
//
// 判定核心：装钩前后线程答复率 + 正确的事件名。

#include <Windows.h>
#include <cstdio>
#include <cstdarg>
#include "../../R3nzSkin/named_objects.hpp"

static void info(const char* f, ...)
{
	va_list a; va_start(a, f); std::vprintf(f, a); std::printf("\n"); va_end(a);
}

struct FindCtx { DWORD pid; HWND hwnd; DWORD tid; };

static BOOL CALLBACK enum_cb(HWND h, LPARAM lp)
{
	auto* c = reinterpret_cast<FindCtx*>(lp);
	DWORD p = 0;
	const DWORD t = ::GetWindowThreadProcessId(h, &p);
	if (p != c->pid) return TRUE;
	if (!::IsWindowVisible(h)) return TRUE;
	WCHAR b[16]{};
	if (::GetWindowTextW(h, b, 16) <= 0) return TRUE;
	c->hwnd = h;
	c->tid = t;
	return FALSE;
}

static int pump_rate(HWND hwnd, int n, DWORD ms)
{
	int ok = 0;
	for (int i = 0; i < n; ++i) {
		DWORD_PTR r = 0;
		if (::SendMessageTimeoutW(hwnd, WM_NULL, 0, 0,
			SMTO_ABORTIFHUNG | SMTO_BLOCK, ms, &r))
			++ok;
		::Sleep(50);
	}
	return ok;
}

int wmain(int argc, wchar_t** argv)
{
	::SetConsoleOutputCP(CP_UTF8);
	DWORD pid = 0;
	const WCHAR* dll = nullptr;
	DWORD waitMs = 10000;

	for (int i = 1; i < argc; ++i) {
		if (!wcscmp(argv[i], L"--pid") && i + 1 < argc) pid = (DWORD)_wtoi(argv[++i]);
		else if (!wcscmp(argv[i], L"--dll") && i + 1 < argc) dll = argv[++i];
		else if (!wcscmp(argv[i], L"--wait") && i + 1 < argc) waitMs = (DWORD)_wtoi(argv[++i]);
	}
	if (!pid || !dll) {
		std::printf("用法: r3nz_probe.exe --pid <n> --dll <path> [--wait ms]\n");
		return 1;
	}

	FindCtx c{ pid, nullptr, 0 };
	::EnumWindows(enum_cb, reinterpret_cast<LPARAM>(&c));
	if (!c.hwnd) { info("[FAIL] 找不到目标窗口 (pid=%lu)", pid); return 2; }

	info("目标 hwnd=0x%p pid=%lu tid=%lu", (void*)c.hwnd, pid, c.tid);
	info("DLL  %ls", dll);
	if (c.tid == 0) { info("[FAIL] 窗口 tid=0"); return 2; }

	// R3nzSkin.dll 自己的事件名（hook_entry.cpp:21-22）
	const HANDLE evHooked = ::CreateEventW(nullptr, TRUE, FALSE, L"R3nzSkin_Hooked_v2");
	const HANDLE evReady  = ::CreateEventW(nullptr, TRUE, FALSE, r3nz_named::kReadyEventName);

	const int base = pump_rate(c.hwnd, 5, 500);
	info("[基线] 装钩前 %d/5", base);

	const HMODULE h = ::LoadLibraryW(dll);
	if (!h) { info("[FAIL] LoadLibraryW Win32=%lu", ::GetLastError()); return 3; }
	info("[ OK ] 已在本进程加载 DLL hmod=0x%p", (void*)h);

	const auto proc = reinterpret_cast<HOOKPROC>(::GetProcAddress(h, "R3nzSkinHookProc"));
	if (!proc) { info("[FAIL] 无导出 R3nzSkinHookProc, Win32=%lu", ::GetLastError()); return 3; }
	info("[ OK ] 已取得 R3nzSkinHookProc = 0x%p", (void*)proc);

	const HHOOK hook = ::SetWindowsHookExW(WH_GETMESSAGE, proc, h, c.tid);
	if (!hook) {
		info("[FAIL] SetWindowsHookExW Win32=%lu", ::GetLastError());
		return 4;
	}
	info("[ OK ] 钩子注册成功");

	::PostMessageW(c.hwnd, WM_NULL, 0, 0);
	::PostThreadMessageW(c.tid, WM_NULL, 0, 0);

	const int after = pump_rate(c.hwnd, 5, 500);
	info("[对照] 装钩后 %d/5", after);

	const DWORD wHooked = evHooked ? ::WaitForSingleObject(evHooked, waitMs) : WAIT_TIMEOUT;
	const DWORD wReady  = evReady  ? ::WaitForSingleObject(evReady,  waitMs) : WAIT_TIMEOUT;

	::UnhookWindowsHookEx(hook);
	const int afterUnhook = pump_rate(c.hwnd, 5, 500);
	info("[恢复] 卸钩后 %d/5", afterUnhook);

	std::printf("\n===== 判定 =====\n");
	std::printf("  线程: %d/5 -> %d/5 -> %d/5\n", base, after, afterUnhook);
	std::printf("  R3nzSkin_Hooked_v2 = %s\n", wHooked == WAIT_OBJECT_0 ? "YES" : "NO");
	std::printf("  %ls  = %s\n", r3nz_named::kReadyEventName, wReady  == WAIT_OBJECT_0 ? "YES" : "NO");

	const bool hurt = (afterUnhook < base);
	std::printf("  %s\n", hurt ? "[!] 线程未恢复：装钩拖垮了目标线程" : "[OK] 线程未受损");

	int rc = 0;
	if (wHooked != WAIT_OBJECT_0) rc |= 1;
	if (wReady  != WAIT_OBJECT_0) rc |= 2;
	if (hurt)                     rc |= 4;
	std::printf("  退出码 %d (1=无Hooked 2=无Ready 4=线程受损)\n", rc);
	return rc;
}
