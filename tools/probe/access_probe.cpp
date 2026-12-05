// 进程句柄权限探针 —— 分辨 ACE 到底在哪一层拦截。
//
// ============================ 为什么需要这个探针 ============================
//
// 截至 2026-12-04 13:32，在国服游戏上观测到的事实：
//
//   OpenProcess(VM_OP|VM_WRITE|VM_READ|CREATE_THREAD|QUERY)  -> 成功
//   VirtualAllocEx            (NtAllocateVirtualMemory)      -> Win32=5  ACCESS_DENIED
//   ReadProcessMemory         (NtReadVirtualMemory)          -> 失败
//   NtMapViewOfSection        (映射 section 进目标)           -> 0xC0000022 ACCESS_DENIED
//   SetWindowsHookEx          (注册成功, DLL 不映射)           -> attach=NO
//
// 三种"互相独立"的跨进程内存原语全部 ACCESS_DENIED，而句柄申请成功。
// 这个组合有两个互斥的解释，**它们对项目路线的影响完全相反**：
//
//   假设 A：ObRegisterCallbacks / 内核把 GrantedAccess 掩码**削减**了
//           OpenProcess 本身成功，只是拿到的句柄少了 VM_READ/VM_WRITE 等位。
//           之后的每个操作在"访问检查"这一步就失败——在真正的操作之前。
//           => 任何用户态原语都不可能成功，找第四个原语是徒劳。
//           => 路线到此为止（除驱动层）。
//
//   假设 B：驱动钩住了具体的 syscall（NtReadVirtualMemory / NtAllocateVirtualMemory /
//           NtMapViewOfSection），但句柄的权限是**完整**的。
//           => 说明拦截是按 syscall 点来的，那么未被钩的其它 syscall 仍可能可用。
//           => 值得继续找原语。
//
// **本探针用 NtQueryObject(ObjectBasicInformation) 读回句柄的真实 GrantedAccess，
//   直接分辨 A 和 B。** 这是唯一能把两者分开的观测。
//
// 判读：
//   GrantedAccess < 请求值  ->  假设 A 成立（掩码被削减）
//   GrantedAccess == 请求值 ->  假设 B 成立（权限完整，操作被钩）
//
// 自检：不带 --pid 运行时以自身为目标。自身是被保护进程的对照片：
//   在同一台机器、同一个二进制、同一段代码上，若自身 GrantedAccess 完整，
//   而游戏 GrantedAccess 被削减，则削减确实来自目标进程的保护，而不是探针缺陷。
//   注意：这一条是"同一测量项的两个对象对比"，不是把 testhost 的行为推断到游戏上。

#define _CRT_SECURE_NO_WARNINGS
#include <Windows.h>
#include <winternl.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>

typedef LONG NTSTATUS;
#ifndef NT_SUCCESS
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#endif

typedef NTSTATUS(NTAPI* PFN_NtQueryObject)(HANDLE, ULONG, PVOID, ULONG, PULONG);
typedef NTSTATUS(NTAPI* PFN_NtQueryInformationProcess)(HANDLE, ULONG, PVOID, ULONG, PULONG);
typedef NTSTATUS(NTAPI* PFN_NtReadVirtualMemory)(HANDLE, PVOID, PVOID, SIZE_T, PSIZE_T);
typedef NTSTATUS(NTAPI* PFN_NtAllocateVirtualMemory)(HANDLE, PVOID*, ULONG_PTR, PSIZE_T, ULONG, ULONG);

static PFN_NtQueryObject              pNtQueryObject = nullptr;
static PFN_NtQueryInformationProcess   pNtQueryInformationProcess = nullptr;
static PFN_NtReadVirtualMemory        pNtReadVirtualMemory = nullptr;
static PFN_NtAllocateVirtualMemory    pNtAllocateVirtualMemory = nullptr;

// OBJECT_BASIC_INFORMATION 的 GrantedAccess 在偏移 4。
struct ObjBasicInfo {
	ULONG       Attributes;
	ACCESS_MASK GrantedAccess;
	ULONG       HandleCount;
	ULONG       PointerCount;
	ULONG       Reserved[10];
};

static FILE* g_log = nullptr;

static void put(const char* s)
{
	std::printf("%s", s);
	std::fflush(stdout);
	if (g_log) { std::fputs(s, g_log); std::fflush(g_log); }
}

static void LO(const char* fmt, ...)
{
	char buf[2048]{};
	va_list ap; va_start(ap, fmt);
	std::vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	put(buf); put("\r\n");
}

// 把 ACCESS_MASK 里的进程权限位翻成可读名。
struct RightName { ACCESS_MASK bit; const char* name; };

static const RightName kRights[] = {
	{ PROCESS_TERMINATE,                 "TERMINATE"          },
	{ PROCESS_CREATE_THREAD,             "CREATE_THREAD"      },
	{ PROCESS_SET_SESSIONID,             "SET_SESSIONID"      },
	{ PROCESS_VM_OPERATION,              "VM_OPERATION"       },
	{ PROCESS_VM_READ,                   "VM_READ"            },
	{ PROCESS_VM_WRITE,                  "VM_WRITE"           },
	{ PROCESS_DUP_HANDLE,                "DUP_HANDLE"         },
	{ PROCESS_CREATE_PROCESS,            "CREATE_PROCESS"     },
	{ PROCESS_SET_QUOTA,                 "SET_QUOTA"          },
	{ PROCESS_SET_INFORMATION,           "SET_INFORMATION"    },
	{ PROCESS_QUERY_INFORMATION,         "QUERY_INFORMATION"  },
	{ PROCESS_SUSPEND_RESUME,            "SUSPEND_RESUME"     },
};

static void print_mask(const char* label, ACCESS_MASK m)
{
	LO("  %s = 0x%08lX", label, (unsigned long)m);
	char line[1024]{};
	for (const auto& r : kRights) {
		if (m & r.bit) {
			if (std::strlen(line) + std::strlen(r.name) + 2 < sizeof(line)) {
				if (*line) std::strcat(line, " ");
				std::strcat(line, r.name);
			}
		}
	}
	LO("    位: %s", *line ? line : "(无已知进程权限位)");
}

static bool query_granted(HANDLE h, ACCESS_MASK& out, ULONG& attrs, ULONG& handles)
{
	ObjBasicInfo bi{};
	ULONG ret = 0;
	const NTSTATUS st = pNtQueryObject(h, 0 /*ObjectBasicInformation*/,
		&bi, sizeof(bi), &ret);
	if (!NT_SUCCESS(st))
		return false;
	out = bi.GrantedAccess;
	attrs = bi.Attributes;
	handles = bi.HandleCount;
	return true;
}

static const char* status_text(NTSTATUS st)
{
	switch ((unsigned long)st) {
	case 0x00000000UL: return "STATUS_SUCCESS";
	case 0xC0000022UL: return "STATUS_ACCESS_DENIED";
	case 0xC00000BBUL: return "STATUS_NOT_SUPPORTED";
	case 0xC0000008UL: return "STATUS_INVALID_HANDLE";
	case 0xC0000034UL: return "STATUS_OBJECT_NAME_NOT_FOUND";
	case 0xC00000F4UL: return "STATUS_INVALID_PARAMETER_6";
	default:           return "(见状态码)";
	}
}

// 单项权限申请，返回 OpenProcess 是否成功，并读回真实 GrantedAccess。
static void probe_single(DWORD pid, ACCESS_MASK requested, const char* name,
	ACCESS_MASK& grantedOut, bool& openedOut)
{
	grantedOut = 0;
	openedOut = false;

	const HANDLE h = ::OpenProcess(requested, FALSE, pid);
	if (!h) {
		LO("[----] %-20s 请求 0x%08lX -> OpenProcess 失败, Win32=%lu",
			name, (unsigned long)requested, ::GetLastError());
		return;
	}
	openedOut = true;

	ACCESS_MASK g = 0; ULONG attrs = 0, cnt = 0;
	if (!query_granted(h, g, attrs, cnt)) {
		LO("[????] %-20s 请求 0x%08lX -> 句柄成功但 NtQueryObject 失败, Win32=%lu",
			name, (unsigned long)requested, ::GetLastError());
		::CloseHandle(h);
		return;
	}
	grantedOut = g;

	const ACCESS_MASK missing = requested & ~g;
	if (missing == 0) {
		LO("[ OK ] %-20s 请求 0x%08lX -> 实得 0x%08lX  (完整)",
			name, (unsigned long)requested, (unsigned long)g);
	} else {
		LO("[CUT ] %-20s 请求 0x%08lX -> 实得 0x%08lX  缺失 0x%08lX",
			name, (unsigned long)requested, (unsigned long)g, (unsigned long)missing);
	}
	::CloseHandle(h);
}

static int integrity_of(HANDLE proc)
{
	HANDLE tok = nullptr;
	if (!::OpenProcessToken(proc, TOKEN_QUERY, &tok)) return -1;
	BYTE buf[256]{};
	DWORD need = 0;
	const auto cls = static_cast<TOKEN_INFORMATION_CLASS>(25);
	if (!::GetTokenInformation(tok, cls, buf, sizeof(buf), &need)) {
		::CloseHandle(tok); return -1;
	}
	::CloseHandle(tok);
	auto* label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf);
	if (!label->Label.Sid) return -1;
	const DWORD* sub = reinterpret_cast<const DWORD*>(::GetSidSubAuthority(label->Label.Sid, 0));
	return sub ? static_cast<int>(*sub) : -1;
}

int wmain(int argc, wchar_t** argv)
{
	::SetConsoleOutputCP(CP_UTF8);

	DWORD pid = 0;
	for (int i = 1; i < argc; ++i) {
		if (!::wcscmp(argv[i], L"--pid") && i + 1 < argc) pid = (DWORD)_wtoi(argv[++i]);
	}
	bool selfTest = false;
	if (!pid) { pid = ::GetCurrentProcessId(); selfTest = true; }

	const HMODULE nt = ::GetModuleHandleW(L"ntdll.dll");
	pNtQueryObject = (PFN_NtQueryObject)::GetProcAddress(nt, "NtQueryObject");
	pNtQueryInformationProcess = (PFN_NtQueryInformationProcess)::GetProcAddress(nt, "NtQueryInformationProcess");
	pNtReadVirtualMemory = (PFN_NtReadVirtualMemory)::GetProcAddress(nt, "NtReadVirtualMemory");
	pNtAllocateVirtualMemory = (PFN_NtAllocateVirtualMemory)::GetProcAddress(nt, "NtAllocateVirtualMemory");
	if (!pNtQueryObject || !pNtQueryInformationProcess || !pNtReadVirtualMemory || !pNtAllocateVirtualMemory) {
		std::printf("[FAIL] ntdll 绑定失败\n");
		return 1;
	}

	// 日志落到 %TEMP%，与进程内证据分开
	{
		wchar_t dir[MAX_PATH]{}, path[MAX_PATH]{};
		::GetTempPathW(MAX_PATH, dir);
		::swprintf_s(path, L"%lsaccess_probe_%lu.log", dir, pid);
		::_wfopen_s(&g_log, path, L"w");
	}

	LO("===== 进程句柄权限探针（分辨 掩码削减 vs syscall 钩子）=====");
	if (selfTest)
		LO("*** 自检模式：目标 = 本进程（未受保护的对照组）***");
	LO("目标 pid : %lu", pid);

	const int selfIl = integrity_of(::GetCurrentProcess());
	LO("调用方 IL: %d", selfIl);

	HANDLE hp = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (hp) {
		const int tIl = integrity_of(hp);
		LO("目标   IL: %d", tIl);
		wchar_t img[MAX_PATH]{};
		DWORD n = MAX_PATH;
		if (::QueryFullProcessImageNameW(hp, 0, img, &n))
			LO("目标映像 : %ls", img);
		::CloseHandle(hp);
	} else {
		LO("[info] 连 QUERY_LIMITED_INFORMATION 都拿不到, Win32=%lu", ::GetLastError());
	}
	LO("");

	// ===== 第一步：逐项申请权限，读回真实 GrantedAccess =====
	LO("--- 1. 单项权限申请 vs 实得掩码 ---");
	struct Item { ACCESS_MASK mask; const char* name; };
	const Item items[] = {
		{ PROCESS_QUERY_LIMITED_INFORMATION, "QUERY_LIMITED_INFO" },
		{ PROCESS_QUERY_INFORMATION,         "QUERY_INFORMATION"  },
		{ PROCESS_VM_READ,                   "VM_READ"            },
		{ PROCESS_VM_WRITE,                  "VM_WRITE"           },
		{ PROCESS_VM_OPERATION,              "VM_OPERATION"       },
		{ PROCESS_CREATE_THREAD,             "CREATE_THREAD"      },
		{ PROCESS_SUSPEND_RESUME,            "SUSPEND_RESUME"     },
		{ PROCESS_DUP_HANDLE,                "DUP_HANDLE"         },
	};

	int cutCount = 0, okCount = 0;
	ACCESS_MASK fullRequest = PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ |
		PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION;

	for (const auto& it : items) {
		ACCESS_MASK g = 0; bool opened = false;
		probe_single(pid, it.mask, it.name, g, opened);
		if (opened) {
			if ((it.mask & ~g) != 0) ++cutCount; else ++okCount;
		}
	}
	LO("");

	// ===== 第二步：完整掩码申请，这是最关键的一条 =====
	LO("--- 2. 完整注入权限掩码 ---");
	ACCESS_MASK grantedFull = 0; bool openedFull = false;
	probe_single(pid, fullRequest, "FULL_INJECT_MASK", grantedFull, openedFull);
	if (openedFull) {
		print_mask("请求", fullRequest);
		print_mask("实得", grantedFull);
	}

	LO("");
	LO("--- 3. 判定 ---");
	if (!openedFull) {
		LO("[结论] OpenProcess 直接失败 —— 连句柄都拿不到，无法区分 A/B。");
	} else if ((fullRequest & ~grantedFull) != 0) {
		LO("[结论] **假设 A 成立：GrantedAccess 被削减**");
		LO("        请求 0x%08lX，实得 0x%08lX，缺失位 0x%08lX",
			(unsigned long)fullRequest, (unsigned long)grantedFull,
			(unsigned long)(fullRequest & ~grantedFull));
		LO("        OpenProcess 成功是假象——句柄拿到了，但权限位被剥掉了。");
		LO("        后续每个操作都在内核访问检查处失败，早于任何 syscall 钩子。");
		LO("        => 换第 4、第 5 种用户态原语同样不可能成功。");
	} else {
		LO("[结论] **假设 B 成立：GrantedAccess 完整，操作本身被拦**");
		LO("        句柄权限齐全（0x%08lX），说明拦截发生在具体操作上。",
			(unsigned long)grantedFull);
		LO("        => 未被钩的其它 syscall 仍可能可用，值得继续找原语。");
	}
	LO("");

	// ===== 第四步：在同一句柄上实测各操作的 NTSTATUS =====
	if (openedFull) {
		const HANDLE h = ::OpenProcess(fullRequest, FALSE, pid);
		if (h) {
			LO("--- 4. 操作级实测（同一句柄）---");

			// 4a. 取 PEB 地址 —— NtQueryInformationProcess 是否放行
			PROCESS_BASIC_INFORMATION pbi{};
			ULONG ret = 0;
			NTSTATUS st = pNtQueryInformationProcess(h, 0, &pbi, sizeof(pbi), &ret);
			if (NT_SUCCESS(st) && pbi.PebBaseAddress) {
				LO("[ OK ] NtQueryInformationProcess(ProcessBasicInformation) 成功, PEB=0x%p",
					pbi.PebBaseAddress);

				// 4b. 读 PEB 前 8 字节
				ULONGLONG v = 0; SIZE_T got = 0;
				NTSTATUS rs = pNtReadVirtualMemory(h, pbi.PebBaseAddress, &v, sizeof(v), &got);
				LO("%s NtReadVirtualMemory(PEB) status=0x%08lX %s, 读回=%llu 字节",
					NT_SUCCESS(rs) ? "[ OK ]" : "[FAIL]",
					(unsigned long)rs, status_text(rs), (unsigned long long)got);
			} else {
				LO("[FAIL] NtQueryInformationProcess 失败, status=0x%08lX %s",
					(unsigned long)st, status_text(st));
			}

			// 4c. 分配内存 —— 与 14.7 的 VirtualAllocEx 对应，但走裸 syscall
			void* base = nullptr;
			SIZE_T size = 0x1000;
			NTSTATUS as = pNtAllocateVirtualMemory(h, &base, 0, &size,
				MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
			LO("%s NtAllocateVirtualMemory status=0x%08lX %s%s",
				NT_SUCCESS(as) ? "[ OK ]" : "[FAIL]",
				(unsigned long)as, status_text(as),
				NT_SUCCESS(as) ? "" : "  <- 与 14.7 一致，分配层被拒");
			if (NT_SUCCESS(as) && base) {
				// 分配意外成功：就地释放，不留残留
				SIZE_T rs2 = 0;
				typedef NTSTATUS(NTAPI* PFN_NtFree)(HANDLE, PVOID*, PSIZE_T, ULONG);
				auto pFree = (PFN_NtFree)::GetProcAddress(nt, "NtFreeVirtualMemory");
				if (pFree) pFree(h, &base, &rs2, MEM_RELEASE);
				LO("        已就地释放（不写入任何内容）");
			}
			::CloseHandle(h);
		}
	}

	LO("");
	LO("===== 完 =====");
	if (g_log) std::fclose(g_log);
	return 0;
}
