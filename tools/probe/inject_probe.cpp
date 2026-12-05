// 探测本环境是否允许跨进程代码注入。
//
// 目的：在拿 SetWindowsHookEx 去printf"注入失败"之前，先确认底层原语到底能不能用。
//   VirtualAllocEx / WriteProcessMemory / CreateRemoteThread 任一被拦，
//   说明这是**环境限制**，不是我们的钩子逻辑有问题，结论就不能套用到真机游戏上。
//
// 同时打印调用方与目标的完整性级别（IL）。UIPI 的典型表现就是：
//   SetWindowsHookEx 返回成功，但 DLL 永远不加载 —— 与本次观察完全一致。

#include <Windows.h>
#include <Psapi.h>
#include <cstdio>
#include <cstdarg>
#include <string>

static void ok(const char* fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	std::printf("[ OK ] "); std::vprintf(fmt, ap); std::printf("\n");
	va_end(ap);
}
static void bad(const char* fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	std::printf("[FAIL] "); std::vprintf(fmt, ap); std::printf("\n");
	va_end(ap);
}

// 取进程完整性级别。失败返回 -1。
static int integrity_of(HANDLE proc)
{
	HANDLE tok = nullptr;
	if (!::OpenProcessToken(proc, TOKEN_QUERY, &tok))
		return -1;

	BYTE buf[256]{};
	DWORD need = 0;
	const auto cls = static_cast<TOKEN_INFORMATION_CLASS>(25); // TokenIntegrityLevel
	if (!::GetTokenInformation(tok, cls, buf, sizeof(buf), &need)) {
		::CloseHandle(tok);
		return -1;
	}
	::CloseHandle(tok);

	auto* label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf);
	if (!label->Label.Sid)
		return -1;
	const DWORD* sub = reinterpret_cast<const DWORD*>(
		::GetSidSubAuthority(label->Label.Sid, 0));
	return sub ? static_cast<int>(*sub) : -1;
}

static const char* il_name(int il)
{
	switch (il) {
	case 0x0000: return "Untrusted";
	case 0x1000: return "Low";
	case 0x2000: return "Medium";
	case 0x2100: return "MediumPlus";
	case 0x3000: return "High";
	case 0x4000: return "System";
	default:     return "?";
	}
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
	if (!pid || !dll) {
		std::printf("用法: inject_probe.exe --pid <n> --dll <path>\n");
		return 1;
	}

	std::printf("===== 跨进程注入原语探测 =====\n");
	const int selfIl = integrity_of(::GetCurrentProcess());
	std::printf("调用方 IL: %d (%s)\n", selfIl, il_name(selfIl));

	const HANDLE hp = ::OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid);
	if (!hp) {
		bad("OpenProcess(QUERY) 失败, Win32=%lu", ::GetLastError());
		return 2;
	}
	const int targetIl = integrity_of(hp);
	std::printf("目标   IL: %d (%s)\n", targetIl, il_name(targetIl));
	::CloseHandle(hp);

	if (selfIl >= 0 && targetIl >= 0 && targetIl > selfIl)
		std::printf("[提示] 目标 IL 高于调用方 —— UIPI 会静默拦截映射，\n"
		            "       且 SetWindowsHookEx 仍可能返回成功。\n");

	// 完整权限句柄
	const HANDLE h = ::OpenProcess(
		PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ |
		PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION,
		FALSE, pid);
	if (!h) {
		bad("OpenProcess(VM_WRITE|CREATE_THREAD) 失败, Win32=%lu", ::GetLastError());
		std::printf("      => 跨进程注入在本环境不可用\n");
		return 2;
	}
	ok("OpenProcess(VM_WRITE|VM_OPERATION|CREATE_THREAD) 成功");

	// 1. VirtualAllocEx
	wchar_t full[MAX_PATH]{};
	::GetFullPathNameW(dll, MAX_PATH, full, nullptr);
	const SIZE_T bytes = (wcslen(full) + 1) * sizeof(wchar_t);

	void* remote = ::VirtualAllocEx(h, nullptr, bytes, MEM_COMMIT | MEM_RESERVE,
		PAGE_READWRITE);
	if (!remote) {
		bad("VirtualAllocEx 失败, Win32=%lu => 注入原语被拦", ::GetLastError());
		::CloseHandle(h);
		return 3;
	}
	ok("VirtualAllocEx 成功 @ %p (%llu 字节)", remote, (unsigned long long)bytes);

	// 2. WriteProcessMemory
	SIZE_T written = 0;
	if (!::WriteProcessMemory(h, remote, full, bytes, &written)) {
		bad("WriteProcessMemory 失败, Win32=%lu => 注入原语被拦", ::GetLastError());
		::VirtualFreeEx(h, remote, 0, MEM_RELEASE);
		::CloseHandle(h);
		return 3;
	}
	ok("WriteProcessMemory 成功 (%llu 字节)", (unsigned long long)written);

	// 3. CreateRemoteThread(LoadLibraryW)
	const HMODULE k32 = ::GetModuleHandleW(L"kernel32.dll");
	const auto loadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(
		::GetProcAddress(k32, "LoadLibraryW"));

	const HANDLE rt = ::CreateRemoteThread(h, nullptr, 0, loadLib, remote, 0, nullptr);
	if (!rt) {
		bad("CreateRemoteThread 失败, Win32=%lu => 注入原语被拦", ::GetLastError());
		::VirtualFreeEx(h, remote, 0, MEM_RELEASE);
		::CloseHandle(h);
		return 3;
	}
	ok("CreateRemoteThread 成功");

	const DWORD w = ::WaitForSingleObject(rt, 5000);
	if (w != WAIT_OBJECT_0) {
		bad("远程线程 5 秒内未结束 (wait=%lu)", w);
	} else {
		DWORD code = 0;
		::GetExitCodeThread(rt, &code);
		std::printf("[结果] 远程 LoadLibraryW 返回值 = 0x%lX\n", code);
		if (code == 0)
			bad("远程 LoadLibraryW 返回 NULL —— DLL 未加载");
		else
			ok("远程 LoadLibraryW 成功，DLL 已加载 @ 0x%lX", code);
	}

	::CloseHandle(rt);
	::VirtualFreeEx(h, remote, 0, MEM_RELEASE);
	::CloseHandle(h);

	// 复核：枚举目标模块
	const HANDLE hq = ::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
	if (hq) {
		HMODULE mods[512]{};
		DWORD need = 0;
		if (::K32EnumProcessModulesEx(hq, mods, sizeof(mods), &need, LIST_MODULES_ALL)) {
			bool found = false;
			const DWORD n = need / sizeof(HMODULE);
			for (DWORD i = 0; i < n && i < 512; ++i) {
				wchar_t p[MAX_PATH]{};
				if (::K32GetModuleFileNameExW(hq, mods[i], p, MAX_PATH)
					&& ::wcsstr(p, L"hookprobe.dll")) { found = true; break; }
			}
			std::printf("[复核] %lu 个模块 -> hookprobe.dll %s\n", n, found ? "已加载" : "未加载");
		}
		::CloseHandle(hq);
	}
	return 0;
}
