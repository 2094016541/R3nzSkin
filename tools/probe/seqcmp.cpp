// 对照实验：改前 vs 改后两种"装钩后探测序列"，测同一目标线程的应答率。
//
// 目的：直接回答"连续 5 次 SMTO_BLOCK 阻塞探测是否拖垮目标线程"。
//
// 两组唯一差异是探测序列：
//   A(改前): SetHook -> PostThreadMessage x5 -> SendMessageTimeoutW(500ms, SMTO_BLOCK) x5
//   B(改后): SetHook -> PostMessage x5        -> SendMessageTimeoutW(2000ms, 无 SMTO_BLOCK) x1
//
// 判定量：装钩后应答率、Hooked 事件、卸钩后是否恢复。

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
	c->hwnd = h; c->tid = t;
	return FALSE;
}

static int pump(HWND hwnd, int n, DWORD ms)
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

// mode: 0 = 改前序列, 1 = 改后序列
static int run_case(int mode, const wchar_t* dll, DWORD pid)
{
	FindCtx c{ pid, nullptr, 0 };
	::EnumWindows(enum_cb, reinterpret_cast<LPARAM>(&c));
	if (!c.hwnd) { info("[FAIL] 无窗口"); return 2; }

	std::printf("\n===== 序列 %s =====\n", mode == 0 ? "A(改前: 5x500ms SMTO_BLOCK)" : "B(改后: PostMessage + 1x2000ms)");
	info("目标 hwnd=0x%p tid=%lu", (void*)c.hwnd, c.tid);

	const HANDLE evHooked = ::CreateEventW(nullptr, TRUE, FALSE, L"R3nzSkin_Hooked_v2");
	const HANDLE evReady  = ::CreateEventW(nullptr, TRUE, FALSE, r3nz_named::kReadyEventName);

	const int base = pump(c.hwnd, 5, 500);
	info("[基线] %d/5", base);

	const HMODULE h = ::LoadLibraryW(dll);
	if (!h) { info("[FAIL] LoadLibrary Win32=%lu", ::GetLastError()); return 3; }
	const auto proc = reinterpret_cast<HOOKPROC>(::GetProcAddress(h, "R3nzSkinHookProc"));
	if (!proc) { info("[FAIL] 无导出"); return 3; }

	const HHOOK hook = ::SetWindowsHookExW(WH_GETMESSAGE, proc, h, c.tid);
	if (!hook) { info("[FAIL] SetWindowsHookExW Win32=%lu", ::GetLastError()); return 4; }
	info("[ OK ] 钩子注册成功");

	DWORD t0 = ::GetTickCount();
	int after = 0;

	if (mode == 0) {
		// 改前：PostThreadMessage x5，然后 5 次 SMTO_BLOCK 500ms
		for (int k = 0; k < 5; ++k) { ::PostThreadMessageW(c.tid, WM_NULL, 0, 0); ::Sleep(50); }
		int sent = 0;
		for (int k = 0; k < 5; ++k) {
			DWORD_PTR r = 0;
			if (::SendMessageTimeoutW(c.hwnd, WM_NULL, 0, 0,
				SMTO_ABORTIFHUNG | SMTO_BLOCK, 500, &r))
				++sent;
			::Sleep(50);
		}
		after = sent;
		info("[装钩后] %d/5  (耗时 %lu ms)", sent, ::GetTickCount() - t0);
	} else {
		// 改后：PostMessage x5 + 单次 2000ms 无 BLOCK
		int posted = 0;
		for (int k = 0; k < 5; ++k) {
			if (::PostMessageW(c.hwnd, WM_NULL, 0, 0)) ++posted;
			::Sleep(50);
		}
		info("  PostMessage %d/5", posted);
		DWORD_PTR r = 0;
		const auto ok = ::SendMessageTimeoutW(c.hwnd, WM_NULL, 0, 0,
			SMTO_ABORTIFHUNG, 2000, &r);
		after = ok ? 5 : 0;   // 单次探测，语义上等价于 0 或 5
		info("[装钩后] 单次探测 %s  (耗时 %lu ms)", ok ? "应答" : "超时", ::GetTickCount() - t0);
	}

	const DWORD wHooked = evHooked ? ::WaitForSingleObject(evHooked, 8000) : WAIT_TIMEOUT;
	info("R3nzSkin_Hooked_v2 = %s", wHooked == WAIT_OBJECT_0 ? "YES" : "NO");

	::UnhookWindowsHookEx(hook);
	const int rec = pump(c.hwnd, 5, 500);
	info("[卸钩后] %d/5", rec);

	std::printf("--- 摘要: 基线 %d/5 | 装钩后 %d | 卸钩后 %d/5 | Hooked=%s ---\n",
		base, after, rec, wHooked == WAIT_OBJECT_0 ? "YES" : "NO");

	if (evHooked) ::CloseHandle(evHooked);
	if (evReady) ::CloseHandle(evReady);
	return 0;
}

int wmain(int argc, wchar_t** argv)
{
	::SetConsoleOutputCP(CP_UTF8);
	DWORD pid = 0;
	const WCHAR* dll = nullptr;
	for (int i = 1; i < argc; ++i) {
		if (!wcscmp(argv[i], L"--pid") && i + 1 < argc) pid = (DWORD)_wtoi(argv[++i]);
		else if (!wcscmp(argv[i], L"--dll") && i + 1 < argc) dll = argv[++i];
	}
	if (!pid || !dll) { std::printf("用法: seqcmp.exe --pid <n> --dll <path>\n"); return 1; }

	run_case(0, dll, pid);
	run_case(1, dll, pid);
	return 0;
}
