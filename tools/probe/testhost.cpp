// 对照用的"标准消息泵"宿主进程。
//
// 作用：在没有游戏的情况下验证 hook_probe.exe + hookprobe.dll 这套工具本身是否有效。
// 它就是一个最普通的 Win32 窗口 + GetMessage/DispatchMessage 循环。
//
// 若探针在它身上能拿到 attach + hooked 两个事件，说明工具链正确；
// 那么之后在游戏进程上"只有 attach 没有 hooked"或"连 attach 都没有"才有诊断意义。
//
// 窗口标题初始为 "League of Legends (TM) Client"，启动后标题会被改成带 pid/tid 的字符串。
//
// 为什么用这个标题：注入器 find_target() 有硬性门槛——窗口必须可见且标题含
// "league of legends"（injector.cpp:288/294）。用真实游戏的窗口标题，
// 才能让 testhost 走完注入器的完整目标选择路径，从而在非管理员环境下
// 端到端验证注入流程。
//
// 探针按标题子串 "League of Legends" 匹配即可。

#include <Windows.h>

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg) {
	case WM_DESTROY:
		::PostQuitMessage(0);
		return 0;
	default:
		return ::DefWindowProcW(hwnd, msg, wParam, lParam);
	}
}

static void append_num(wchar_t* buf, int& i, DWORD v)
{
	wchar_t d[16];
	int n = 0;
	do { d[n++] = static_cast<wchar_t>(L'0' + (v % 10u)); v /= 10u; } while (v);
	while (n) buf[i++] = d[--n];
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, PWSTR cmd, int show)
{
	(void)hPrev; (void)cmd;

	WNDCLASSW wc{};
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInst;
	wc.lpszClassName = L"R3nzProbeTestHostClass";
	::RegisterClassW(&wc);

	const HWND hwnd = ::CreateWindowExW(0, wc.lpszClassName, L"League of Legends (TM) Client",
		WS_OVERLAPPEDWINDOW, 200, 200, 520, 260, nullptr, nullptr, hInst, nullptr);
	if (!hwnd)
		return 1;

	::ShowWindow(hwnd, show);
	::UpdateWindow(hwnd);

	// 标题里带上 pid/tid，方便探针用命令行指定，也方便肉眼核对。
	{
		wchar_t buf[160];
		int i = 0;
		for (const wchar_t* p = L"League of Legends (TM) Client pid="; *p; ++p) buf[i++] = *p;
		append_num(buf, i, ::GetCurrentProcessId());
		for (const wchar_t* p = L" tid="; *p; ++p) buf[i++] = *p;
		append_num(buf, i, ::GetCurrentThreadId());
		buf[i] = 0;
		::SetWindowTextW(hwnd, buf);
	}

	MSG msg{};
	// 标准消息泵：这正是 WH_GETMESSAGE 钩子被回调的条件。
	while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
		::TranslateMessage(&msg);
		::DispatchMessageW(&msg);
	}
	return 0;
}
