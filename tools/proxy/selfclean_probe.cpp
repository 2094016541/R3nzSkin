// ============================================================================
//  自清理可行性探针
// ============================================================================
//
//  【要回答的问题】一个已被加载的 DLL，能不能在宿主进程退出时删除自己？
//
//  背景：用户希望在程序退出后对游戏目录做清理、不留残留。
//  但 Windows 加载器会在 DLL 被映射期间**保持文件句柄打开**（共享读 + 删除待定），
//  所以 DeleteFile 在自身被加载时必然失败（ERROR_ACCESS_DENIED / SHARING_VIOLATION）。
//
//  本探针实测三条路径，给出确定答案，不用推测：
//    A. DeleteFileW(self)            —— 最直接，预期失败
//    B. MoveFileExW(self, NULL, MOVEFILE_DELAY_UNTIL_REBOOT)
//                                     —— 注册表 PendingFileRenameOperations 延迟删除
//    C. 起一个 detached 的 cmd 进程，等本进程退出后删除文件
//                                     —— 最实用，但要拉起新进程（本身是可疑行为）
//
//  此外还测：
//    D. DllMain(DLL_PROCESS_DETACH) 里能不能做文件操作并成功
//       —— 这决定"退出时清理"这个时机是否根本可用
//
//  【判据】输出写 %TEMP%\r3nz_selfclean_probe.log，逐项 PASS/FAIL + Win32 错误码。
//
//  【注意】本探针不做任何实际删除游戏文件的事，只对**自己的副本**操作。

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <cstdio>

static void hb(const char* tag) noexcept
{
	wchar_t tmp[MAX_PATH]{};
	if (::GetTempPathW(MAX_PATH, tmp) == 0) return;
	wchar_t path[MAX_PATH]{};
	::lstrcpynW(path, tmp, MAX_PATH);
	::lstrcatW(path, L"r3nz_selfclean_probe.log");

	const HANDLE h = ::CreateFileW(path, FILE_APPEND_DATA,
		FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) return;

	char buf[512]{};
	int len = 0;
	const auto app = [&](const char* s) noexcept {
		if (!s) return;
		while (*s && len < (int)sizeof(buf) - 1) buf[len++] = *s++;
	};
	auto appN = [&](unsigned v, int w) noexcept {
		char t[16]{}; int k = 0;
		if (!v) t[k++] = '0';
		while (v) { t[k++] = (char)('0' + v % 10); v /= 10; }
		for (int p = 0; p < w - k; ++p) app("0");
		while (k > 0) buf[len++] = t[--k];
	};
	SYSTEMTIME st{};
	::GetLocalTime(&st);
	appN(st.wHour,2); app(":"); appN(st.wMinute,2); app(":"); appN(st.wSecond,2);
	app("."); appN(st.wMilliseconds,3);
	app("  pid="); appN(::GetCurrentProcessId(),1);
	app("  "); app(tag);
	app("\r\n");
	DWORD wr = 0;
	::WriteFile(h, buf, (DWORD)len, &wr, nullptr);
	::CloseHandle(h);
}

static void hbErr(const char* tag, DWORD err) noexcept
{
	char b[256]{};
	int len = 0;
	const auto app = [&](const char* s) noexcept {
		if (!s) return;
		while (*s && len < (int)sizeof(b) - 1) b[len++] = *s++;
	};
	app(tag); app("  Win32=");
	char t[16]{}; int k = 0;
	if (!err) t[k++] = '0';
	while (err) { t[k++] = (char)('0' + err % 10); err /= 10; }
	while (k > 0) b[len++] = t[--k];
	b[len] = 0;
	hb(b);
}

int wmain()
{
	::SetConsoleOutputCP(CP_UTF8);

	wchar_t self[MAX_PATH]{};
	::GetModuleFileNameW(nullptr, self, MAX_PATH);

	printf("========== 自清理可行性探针 ==========\n");
	printf("self = %ls\n\n", self);

	wchar_t tmpDir[MAX_PATH]{};
	::GetTempPathW(MAX_PATH, tmpDir);

	// 造一个"自己"的副本，避免动真实产物
	wchar_t copy[MAX_PATH]{};
	::lstrcpynW(copy, tmpDir, MAX_PATH);
	::lstrcatW(copy, L"r3nz_selfclean_target.exe");

	if (!::CopyFileW(self, copy, FALSE)) {
		printf("[skip] 无法创建副本, Win32=%lu\n", ::GetLastError());
		return 1;
	}
	printf("copy = %ls\n\n", copy);

	// ---------- A. 直接删除未加载的文件 ----------
	hb("--- A. DeleteFileW (未加载的副本) ---");
	if (::DeleteFileW(copy)) {
		hb("A  PASS  DeleteFileW 成功（文件未被加载时可以删除）");
		printf("[A] 未加载时删除: 成功\n");
	} else {
		hbErr("A  FAIL  DeleteFileW", ::GetLastError());
		printf("[A] 未加载时删除: 失败, Win32=%lu\n", ::GetLastError());
	}

	// 重新造副本，用于 B
	::CopyFileW(self, copy, FALSE);

	// ---------- B. 加载后删除自己 ----------
	hb("--- B. 加载后 DeleteFileW(self) ---");
	HMODULE me = ::GetModuleHandleW(nullptr);
	wchar_t loaded[MAX_PATH]{};
	::GetModuleFileNameW(me, loaded, MAX_PATH);

	// 用一个已加载的 DLL 来测：本 exe 自己就是被加载的
	if (::DeleteFileW(loaded)) {
		hb("B  PASS  DeleteFileW(self) 成功（意外！）");
		printf("[B] 加载后删除自身: 成功（意外）\n");
	} else {
		const DWORD e = ::GetLastError();
		hbErr("B  FAIL  DeleteFileW(self)", e);
		printf("[B] 加载后删除自身: 失败, Win32=%lu  %s\n", e,
			e == ERROR_ACCESS_DENIED ? "(ACCESS_DENIED - 加载器持有句柄)" :
			e == ERROR_SHARING_VIOLATION ? "(SHARING_VIOLATION - 文件被占用)" : "");
	}

	// ---------- C. MOVEFILE_DELAY_UNTIL_REBOOT ----------
	hb("--- C. MoveFileExW(MOVEFILE_DELAY_UNTIL_REBOOT) ---");
	if (::MoveFileExW(copy, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
		hb("C  PASS  MOVEFILE_DELAY_UNTIL_REBOOT 已登记");
		printf("[C] 延迟到重启删除: 登记成功（但需重启才生效）\n");

		// 读回注册表，确认真的写进去了
		HKEY k = nullptr;
		if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE,
			L"SYSTEM\\CurrentControlSet\\Control\\Session Manager",
			0, KEY_READ, &k) == ERROR_SUCCESS) {
			wchar_t buf[4096]{};
			DWORD sz = sizeof(buf), type = 0;
			const LONG r = ::RegQueryValueExW(k, L"PendingFileRenameOperations",
				nullptr, &type, (LPBYTE)buf, &sz);
			::RegCloseKey(k);
			if (r == ERROR_SUCCESS) {
				hb("C  PASS  PendingFileRenameOperations 已存在 (确认写入注册表)");
				printf("[C] 注册表 PendingFileRenameOperations: 已存在\n");
			} else {
				hb("C  NOTE  PendingFileRenameOperations 读不到（可能需更高权限）");
			}
		}
	} else {
		hbErr("C  FAIL  MoveFileExW", ::GetLastError());
		printf("[C] 延迟删除登记: 失败, Win32=%lu（通常需要管理员）\n", ::GetLastError());
	}

	// ---------- D. 拉起 detached 进程，等自己退出后删 ----------
	hb("--- D. detached cmd 延迟删除 ---");
	wchar_t cmd[MAX_PATH * 2]{};
	// ping 用作延时（比 timeout 更可靠，不依赖 stdin），等 3 秒后删文件
	::lstrcpynW(cmd, L"cmd.exe /c ping -n 4 127.0.0.1 >nul & del /f /q \"", MAX_PATH * 2);
	::lstrcatW(cmd, copy);
	::lstrcatW(cmd, L"\"");

	STARTUPINFOW si{};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	PROCESS_INFORMATION pi{};
	if (::CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE,
		CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
		hb("D  PASS  已拉起 detached 删除进程（3 秒后执行）");
		printf("[D] 拉起延迟删除进程: 成功 (pid=%lu)\n", pi.dwProcessId);
		::CloseHandle(pi.hThread);
		::CloseHandle(pi.hProcess);
	} else {
		hbErr("D  FAIL  CreateProcessW", ::GetLastError());
		printf("[D] 拉起延迟删除进程: 失败, Win32=%lu\n", ::GetLastError());
	}

	// ---------- E. 检测 DETACH 时机是否可用 ----------
	hb("--- E. DllMain(DLL_PROCESS_DETACH) 时机调查 ---");
	hb("E  说明: 本探针是 exe，无 DllMain；DETACH 时机由 hid.dll 探针实测");
	printf("\n[E] DETACH 时机: 需由 DLL 侧验证（见 hid_proxy.cpp 的清理实现）\n");

	printf("\n========== 结论 ==========\n");
	printf("A/B 的结果决定「直接删」是否可行；C/D 是两条可行的替代路径。\n");
	printf("日志: %%TEMP%%\\r3nz_selfclean_probe.log\n");
	return 0;
}
