// 最小钩子探针 —— 只回答一个问题：SetWindowsHookEx 能不能把 DLL 送进目标进程？
//
// 与 tools\injector\injector.cpp 的区别：这里不关心换肤，只关心"映射发生与否"，
// 因此去掉所有可能干扰的因素（不链接 MSVCP/D3DCOMPILER、不做扫描、不起线程）。
//
// 测量顺序（这是本工具的核心，改顺序会毁掉对照意义）：
//   1. 装钩前   WM_NULL x5  —— 基线，证明目标消息泵此刻健康
//   2. 装钩     SetWindowsHookExW(WH_GETMESSAGE)
//   3. 装钩后   WM_NULL x5  —— 与基线对比，判断"钩子是否拖垮线程"
//   4. 等两个事件：Attach（DLL 已被映射）/ Hooked（回调被调用）
//   5. 卸钩后   WM_NULL x5  —— 若恢复，证明是钩子造成阻塞而非线程本身死亡
//
// 这三段应答率构成一条完整因果链，比单看一个 1/5 信息量大得多。

#include <Windows.h>
#include <Psapi.h>
#include <cstdio>
#include <cstdarg>
#include <string>

static int g_pass = 0;
static int g_fail = 0;

static void ok(const char* fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	std::printf("[ OK ] "); std::vprintf(fmt, ap); std::printf("\n");
	va_end(ap); ++g_pass;
}

static void bad(const char* fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	std::printf("[FAIL] "); std::vprintf(fmt, ap); std::printf("\n");
	va_end(ap); ++g_fail;
}

static void info(const char* fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	std::printf("       "); std::vprintf(fmt, ap); std::printf("\n");
	va_end(ap);
}

// 对窗口发 n 次 WM_NULL，返回成功次数。超时 500ms —— 与 injector.cpp 保持一致，
// 这样两边的数字可以直接对比。
static int pump_rate(HWND hwnd, int n)
{
	int success = 0;
	for (int i = 0; i < n; ++i) {
		DWORD_PTR r = 0;
		if (::SendMessageTimeoutW(hwnd, WM_NULL, 0, 0,
			SMTO_ABORTIFHUNG | SMTO_BLOCK, 500, &r))
			++success;
		else
			info("  WM_NULL #%d 失败, Win32=%lu", i + 1, ::GetLastError());
		::Sleep(50);
	}
	return success;
}

struct Found { HWND hwnd; DWORD pid; DWORD tid; };

struct FindCtx {
	DWORD        wantPid;
	const WCHAR* wantTitle;
	HWND         hwnd;
	DWORD        tid;
};

static BOOL CALLBACK find_proc(HWND h, LPARAM lp)
{
	auto* c = reinterpret_cast<FindCtx*>(lp);
	DWORD wpid = 0;
	const DWORD wtid = ::GetWindowThreadProcessId(h, &wpid);

	if (c->wantTitle && *c->wantTitle) {
		WCHAR buf[512]{};
		if (::GetWindowTextW(h, buf, 512) <= 0) return TRUE;
		if (!::wcsstr(buf, c->wantTitle)) return TRUE;
	} else {
		if (wpid != c->wantPid) return TRUE;
		if (!::IsWindowVisible(h)) return TRUE;
		WCHAR buf[16]{};
		if (::GetWindowTextW(h, buf, 16) <= 0) return TRUE;
	}

	c->hwnd = h;
	c->tid = wtid;
	return FALSE;
}

static bool find_window(DWORD pid, const WCHAR* titleSub, Found& out)
{
	FindCtx c{ pid, titleSub, nullptr, 0 };
	::EnumWindows(find_proc, reinterpret_cast<LPARAM>(&c));
	if (!c.hwnd) return false;

	DWORD realPid = 0;
	::GetWindowThreadProcessId(c.hwnd, &realPid);
	out.hwnd = c.hwnd;
	out.tid = c.tid;
	out.pid = realPid;
	return true;
}

static bool is_admin()
{
	HANDLE tok = nullptr;
	if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &tok))
		return false;
	TOKEN_ELEVATION el{};
	DWORD cb = sizeof(el);
	bool admin = false;
	if (::GetTokenInformation(tok, TokenElevation, &el, cb, &cb))
		admin = el.TokenIsElevated != 0;
	::CloseHandle(tok);
	return admin;
}

// 事件名必须与 hookprobe.c 内完全一致。
static HANDLE make_event(const WCHAR* prefix, DWORD pid)
{
	WCHAR name[128];
	::swprintf_s(name, L"Local\\%s_%lu", prefix, pid);
	return ::CreateEventW(nullptr, TRUE, FALSE, name);
}

// 自进程对照：在自己的进程里起一个带标准消息泵的线程，钩住它。
//
// 用途：把"钩子机制本身是否可用"与"跨进程注入是否被拦截"分开。
//   自进程成功 + 跨进程失败  => 钩子机制没问题，是跨进程映射被拦（UIPI/完整性/策略）
//   自进程也失败            => 我们的 DLL 或测量方式有问题，不能拿去判断游戏
static int run_self_test(const WCHAR* dllArg)
{
	std::printf("\n===== 自进程对照 (--self) =====\n");

	const HMODULE hmod = ::LoadLibraryW(dllArg);
	if (!hmod) {
		bad("LoadLibraryW(%ls) 失败, Win32=%lu", dllArg, ::GetLastError());
		return 3;
	}
	const auto proc = reinterpret_cast<HOOKPROC>(::GetProcAddress(hmod, "ProbeHookProc"));
	if (!proc) {
		bad("DLL 未导出 ProbeHookProc");
		return 3;
	}

	// 在独立线程上建窗口并跑消息泵，与 testhost 的形态一致。
	struct Ctx { HWND hwnd; DWORD tid; HANDLE evReady; } ctx{ nullptr, 0, nullptr };
	const HANDLE evReady = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	ctx.evReady = evReady;

	auto threadProc = [](LPVOID lp) -> DWORD {
		auto* c = reinterpret_cast<Ctx*>(lp);
		WNDCLASSW wc{};
		wc.lpfnWndProc = ::DefWindowProcW;
		wc.hInstance = ::GetModuleHandleW(nullptr);
		wc.lpszClassName = L"R3nzSelfTestClass";
		::RegisterClassW(&wc);
		c->hwnd = ::CreateWindowExW(0, wc.lpszClassName, L"R3nzSelfTest",
			WS_OVERLAPPEDWINDOW, 0, 0, 200, 120, nullptr, nullptr,
			::GetModuleHandleW(nullptr), nullptr);
		c->tid = ::GetCurrentThreadId();
		::SetEvent(c->evReady);
		MSG msg{};
		while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
			::TranslateMessage(&msg);
			::DispatchMessageW(&msg);
		}
		return 0;
	};

	const HANDLE th = ::CreateThread(nullptr, 0,
		reinterpret_cast<LPTHREAD_START_ROUTINE>(+threadProc), &ctx, 0, nullptr);
	if (!th) {
		bad("CreateThread 失败, Win32=%lu", ::GetLastError());
		return 3;
	}
	::WaitForSingleObject(evReady, 5000);
	if (!ctx.hwnd || !ctx.tid) {
		bad("自进程窗口创建失败");
		return 3;
	}
	ok("自进程窗口 hwnd=0x%p tid=%lu", (void*)ctx.hwnd, ctx.tid);

	// 清 marker
	wchar_t dir[MAX_PATH]{};
	::GetTempPathW(MAX_PATH, dir);
	wchar_t alog[MAX_PATH]{}, hlog[MAX_PATH]{};
	::swprintf_s(alog, L"%sr3nz_probe_attach_%lu.log", dir, ::GetCurrentProcessId());
	::swprintf_s(hlog, L"%sr3nz_probe_hooked_%lu.log", dir, ::GetCurrentProcessId());
	::DeleteFileW(alog);
	::DeleteFileW(hlog);

	// 同一 DLL 已在自身进程里，hook 会直接指向它，无需“映射”。
	const HHOOK hook = ::SetWindowsHookExW(WH_GETMESSAGE, proc, hmod, ctx.tid);
	if (!hook) {
		bad("自进程 SetWindowsHookExW 失败, Win32=%lu", ::GetLastError());
		return 3;
	}
	ok("自进程钩子注册成功 hhook=0x%p", (void*)hook);

	::PostMessageW(ctx.hwnd, WM_NULL, 0, 0);
	::PostThreadMessageW(ctx.tid, WM_NULL, 0, 0);
	::Sleep(800);

	const bool hooked = (::GetFileAttributesW(hlog) != INVALID_FILE_ATTRIBUTES);
	if (hooked)
		ok("自进程 HookProc 已被调用 —— 钩子机制本身可用");
	else
		bad("自进程 HookProc 未被调用 —— 钩子机制或测量方式有问题");

	::UnhookWindowsHookEx(hook);
	::PostThreadMessageW(ctx.tid, WM_QUIT, 0, 0);
	::WaitForSingleObject(th, 3000);
	::CloseHandle(th);
	::CloseHandle(evReady);
	return hooked ? 0 : 2;
}

int wmain(int argc, wchar_t** argv)
{
	::SetConsoleOutputCP(CP_UTF8);
	::SetConsoleCP(CP_UTF8);

	const WCHAR* dllArg   = L"hookprobe.dll";
	DWORD        pidArg   = 0;
	const WCHAR* titleArg = nullptr;
	DWORD        waitMs   = 5000;
	bool         selfTest = false;
	const char*  procArg  = nullptr;

	for (int i = 1; i < argc; ++i) {
		if      (!wcscmp(argv[i], L"--dll")   && i + 1 < argc) dllArg   = argv[++i];
		else if (!wcscmp(argv[i], L"--pid")   && i + 1 < argc) pidArg   = (DWORD)_wtoi(argv[++i]);
		else if (!wcscmp(argv[i], L"--title") && i + 1 < argc) titleArg = argv[++i];
		else if (!wcscmp(argv[i], L"--wait")  && i + 1 < argc) waitMs   = (DWORD)_wtoi(argv[++i]);
		else if (!wcscmp(argv[i], L"--self")) selfTest = true;
		else if (!wcscmp(argv[i], L"--proc")  && i + 1 < argc) {
			// 导出名只用于 GetProcAddress，保持 ASCII，直接窄化即可
			static char narrow[128]{};
			::WideCharToMultiByte(CP_ACP, 0, argv[++i], -1, narrow, 127, nullptr, nullptr);
			procArg = narrow;
		}
	}

	if (selfTest) return run_self_test(dllArg);

	std::printf("===== 最小钩子探针 =====\n");
	std::printf("管理员: %s\n", is_admin() ? "是" : "否");
	if (!is_admin())
		std::printf("      提示：目标为 High 完整性时需要管理员，否则映射阶段会被拒。\n");

	Found t{};
	if (!find_window(pidArg, titleArg, t)) {
		bad("未找到目标窗口 (pid=%lu title=%ls)", pidArg, titleArg ? titleArg : L"(未指定)");
		return 2;
	}
	ok("目标窗口 hwnd=0x%p pid=%lu tid=%lu", (void*)t.hwnd, t.pid, t.tid);

	{
		DWORD wp = 0;
		const DWORD wt = ::GetWindowThreadProcessId(t.hwnd, &wp);
		if (wt == t.tid && wp == t.pid)
			ok("自检通过: 窗口 tid/pid 与记录一致");
		else
			bad("自检失败: 窗口 tid=%lu pid=%lu (记录 tid=%lu pid=%lu)", wt, wp, t.tid, t.pid);
	}

	// ---- 1. 装钩前基线 ----
	const int baseline = pump_rate(t.hwnd, 5);
	std::printf("[基线] 装钩前 WM_NULL 应答 %d/5\n", baseline);
	if (baseline == 0) {
		bad("基线为 0 —— 目标消息泵此刻不可用，本工具无法给出有效结论。");
		return 2;
	}

	// ---- 2. 装钩 ----
	const HMODULE hmod = ::LoadLibraryW(dllArg);
	if (!hmod) {
		bad("LoadLibraryW(%ls) 失败, Win32=%lu", dllArg, ::GetLastError());
		return 3;
	}
	ok("已在本进程加载探针 DLL hmod=0x%p", (void*)hmod);

	const auto proc = reinterpret_cast<HOOKPROC>(::GetProcAddress(hmod,
		procArg ? procArg : "ProbeHookProc"));
	if (!proc) {
		bad("DLL 未导出 %s, Win32=%lu", procArg ? procArg : "ProbeHookProc", ::GetLastError());
		return 3;
	}

	// 事件必须在装钩之前创建，否则可能漏掉极快的 attach。
	// 注意：事件只是**辅助**信号。DLL 侧同时还会写 %TEMP%\r3nz_probe_*.log，
	// 文件信号不经过命名对象目录，是判断"代码跑没跑"的主信号。
	const HANDLE evAttach = make_event(L"R3nzProbeAttach", t.pid);
	const HANDLE evHooked = make_event(L"R3nzProbeHooked", t.pid);

	// 清掉上一轮的 marker，避免把旧文件误读成本次证据。
	const auto logPath = [](const wchar_t* prefix, DWORD pid) {
		wchar_t dir[MAX_PATH]{};
		::GetTempPathW(MAX_PATH, dir);
		wchar_t out[MAX_PATH]{};
		::swprintf_s(out, L"%s%s_%lu.log", dir, prefix, pid);
		return std::wstring{ out };
	};
	const std::wstring attachLog = logPath(L"r3nz_probe_attach", t.pid);
	const std::wstring hookedLog = logPath(L"r3nz_probe_hooked", t.pid);
	::DeleteFileW(attachLog.c_str());
	::DeleteFileW(hookedLog.c_str());

	const HHOOK hook = ::SetWindowsHookExW(WH_GETMESSAGE, proc, hmod, t.tid);
	if (!hook) {
		bad("SetWindowsHookExW 失败, Win32=%lu", ::GetLastError());
		return 4;
	}
	ok("钩子注册成功 hhook=0x%p (tid=%lu)", (void*)hook, t.tid);

	// ---- 3. 装钩后应答率 ----
	// 注意：SendMessage 是"直调窗口过程"，消息不进队列。
	// WH_GETMESSAGE 只在目标线程从**队列取出**消息时触发，所以下面这条路径
	// 本身不能触发钩子，它只用来测线程是否被拖垮。
	::PostThreadMessageW(t.tid, WM_NULL, 0, 0);
	const int afterHook = pump_rate(t.hwnd, 5);
	std::printf("[对照] 装钩后 WM_NULL 应答 %d/5  (基线 %d/5)\n", afterHook, baseline);

	// ---- 3b. 真正能触发 WH_GETMESSAGE 的动作：PostMessage 进队列 ----
	// 这是与注入器最关键的分歧点：注入器只用 SendMessageTimeout + PostThreadMessage，
	// 前者不进队列，后者若目标线程无队列会失败；两者都可能让钩子永远没机会触发。
	{
		int posted = 0;
		DWORD lastErr = 0;
		for (int i = 0; i < 5; ++i) {
			if (::PostMessageW(t.hwnd, WM_NULL, 0, 0))
				++posted;
			else
				lastErr = ::GetLastError();
			::Sleep(50);
		}
		int tposted = 0;
		for (int i = 0; i < 5; ++i) {
			if (::PostThreadMessageW(t.tid, WM_NULL, 0, 0))
				++tposted;
			else
				lastErr = ::GetLastError();
			::Sleep(50);
		}
		std::printf("[触发] PostMessage(窗口) %d/5, PostThreadMessage(线程) %d/5, lastErr=%lu\n",
			posted, tposted, lastErr);
	}

	// ---- 4. 等两个信号（事件 + 文件，任一到达即可）----
	const DWORD attachWait = evAttach ? ::WaitForSingleObject(evAttach, waitMs) : WAIT_TIMEOUT;
	const DWORD hookedWait = evHooked ? ::WaitForSingleObject(evHooked, waitMs) : WAIT_TIMEOUT;

	const bool attachFile = (::GetFileAttributesW(attachLog.c_str()) != INVALID_FILE_ATTRIBUTES);
	const bool hookedFile = (::GetFileAttributesW(hookedLog.c_str()) != INVALID_FILE_ATTRIBUTES);
	const bool attachSeen = (attachWait == WAIT_OBJECT_0) || attachFile;
	const bool hookedSeen = (hookedWait == WAIT_OBJECT_0) || hookedFile;

	std::printf("\n===== 判定 =====\n");
	if (attachSeen)
		ok("DLL 已映射进目标进程 (事件=%s 文件=%s)",
			attachWait == WAIT_OBJECT_0 ? "YES" : "NO", attachFile ? "YES" : "NO");
	else
		bad("DLL 未被映射 —— 事件与文件两条信号都没有 (pid=%lu)", t.pid);

	if (hookedSeen)
		ok("HookProc 被调用 (事件=%s 文件=%s)",
			hookedWait == WAIT_OBJECT_0 ? "YES" : "NO", hookedFile ? "YES" : "NO");
	else
		bad("HookProc 未被调用 —— 事件与文件两条信号都没有");

	// 独立第三方信号：直接枚举目标进程模块。权限不足时明确报"无法判断"，
	// 绝不把枚举失败当成"未映射"。
	{
		const HANDLE hp = ::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, t.pid);
		if (!hp) {
			std::printf("[模块] 无法判断: OpenProcess 失败, Win32=%lu\n", ::GetLastError());
		} else {
			HMODULE mods[512]{};
			DWORD need = 0;
			if (::K32EnumProcessModulesEx(hp, mods, sizeof(mods), &need, LIST_MODULES_ALL)) {
				bool found = false;
				const DWORD cnt = need / sizeof(HMODULE);
				for (DWORD i = 0; i < cnt && i < 512; ++i) {
					wchar_t p[MAX_PATH]{};
					if (::K32GetModuleFileNameExW(hp, mods[i], p, MAX_PATH)
						&& ::wcsstr(p, L"hookprobe.dll")) {
						found = true;
						break;
					}
				}
				std::printf("[模块] 枚举成功 %lu 个模块 -> hookprobe.dll %s\n",
					cnt, found ? "已加载" : "未加载");
			} else {
				std::printf("[模块] 无法判断: EnumProcessModulesEx 失败, Win32=%lu\n",
					::GetLastError());
			}
			::CloseHandle(hp);
		}
	}

	// ---- 5. 卸钩后是否恢复 ----
	::UnhookWindowsHookEx(hook);
	const int afterUnhook = pump_rate(t.hwnd, 5);
	std::printf("[恢复] 卸钩后 WM_NULL 应答 %d/5\n", afterUnhook);

	std::printf("\n===== 摘要 =====\n");
	std::printf("  基线 %d/5 -> 装钩后 %d/5 -> 卸钩后 %d/5\n", baseline, afterHook, afterUnhook);
	std::printf("  attach=%s  hooked=%s\n",
		attachWait == WAIT_OBJECT_0 ? "YES" : "NO",
		hookedWait == WAIT_OBJECT_0 ? "YES" : "NO");

	int rc = 0;
	if (attachWait != WAIT_OBJECT_0) rc |= 1;
	if (hookedWait != WAIT_OBJECT_0) rc |= 2;
	if (afterUnhook > afterHook)     rc |= 4;   // 卸钩后恢复 => 钩子是阻塞源
	if (afterUnhook == 0)            rc |= 8;   // 卸钩也不恢复 => 线程已不可用
	std::printf("  退出码 %d (1=未映射 2=回调未触发 4=卸钩后恢复 8=线程未恢复)\n", rc);

	if (evAttach) ::CloseHandle(evAttach);
	if (evHooked) ::CloseHandle(evHooked);

	// 不 FreeLibrary：hook 已卸，但延迟释放更安全；进程退出时自然回收。
	return rc;
}
