// Section 映射注入探针 —— 判定 NtMapViewOfSection 能否作为绕过 ACE 的注入原语。
//
// 背景（见 docs/06 第十四节）：
//   - SetWindowsHookEx 注册成功但 DLL 不映射（attach=NO hooked=NO）
//   - CreateRemoteThread 路线在 VirtualAllocEx 处被拒（Win32=5）
//   => ACE 拦的是 NtAllocateVirtualMemory，不是"持有强权限句柄"
//
// 本探针的核心思路：**完全不用 VirtualAllocEx，也不用 WriteProcessMemory**。
//   1. 在本地造一个文件，把 DLL 路径（宽字符）写进文件头
//   2. NtCreateSection(SEC_COMMIT, PAGE_READWRITE) 从该文件建 section
//   3. NtMapViewOfSection 把 section 映射进目标进程 —— 内存来自 section，不来自分配
//   4. 只读地远程解析目标的 PEB → Ldr → kernel32!LoadLibraryW 地址
//   5. CreateRemoteThread(目标自己的 LoadLibraryW, param=映射基址)
//   6. 判据三层：远程线程返回值 / 目标 Ldr 里是否出现该 DLL / DLL 自己写的 %TEMP% 心跳
//
// 为什么判据可靠：全部证据要么是我们自己读回的内存，要么是 DLL 在目标进程里写的文件。
// 不依赖 EnumProcessModulesEx（它在游戏上必然 Win32=5）。
//
// 退出码：
//   0  全链路成功（DLL 已在目标里加载，且远程 LoadLibraryW 返回非零）
//   3  映射成功但执行未成功（section 可用，线程/加载被拦）
//   4  NtCreateSection 被拦
//   5  NtMapViewOfSection 被拦（关键判据：ACE 是否覆盖 section 映射）
//   6  远程只读解析失败（PEB/Ldr/导出表），无法定位 LoadLibraryW
//   2  OpenProcess 失败

#include <Windows.h>
#include <winternl.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

// ---------------- 日志：同时打屏和落盘 ----------------

static FILE* g_log = nullptr;

static void log_line(const char* s)
{
	std::printf("%s", s);
	std::fflush(stdout);
	if (g_log) { std::fputs(s, g_log); std::fflush(g_log); }
}

static void L(const char* fmt, ...)
{
	char buf[2048]{};
	va_list ap; va_start(ap, fmt);
	std::vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	log_line(buf);
	log_line("\r\n");
}

static void ok(const char* fmt, ...)
{
	char body[1800]{};
	va_list ap; va_start(ap, fmt);
	std::vsnprintf(body, sizeof(body), fmt, ap);
	va_end(ap);
	L("[ OK ] %s", body);
}

static void bad(const char* fmt, ...)
{
	char body[1800]{};
	va_list ap; va_start(ap, fmt);
	std::vsnprintf(body, sizeof(body), fmt, ap);
	va_end(ap);
	L("[FAIL] %s", body);
}

static void note(const char* fmt, ...)
{
	char body[1800]{};
	va_list ap; va_start(ap, fmt);
	std::vsnprintf(body, sizeof(body), fmt, ap);
	va_end(ap);
	L("[info] %s", body);
}

// ---------------- ntdll 动态绑定 ----------------

typedef LONG NTSTATUS;
#ifndef NT_SUCCESS
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#endif
#ifndef STATUS_INFO_LENGTH_MISMATCH
#define STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004L)
#endif

typedef NTSTATUS(NTAPI* PFN_NtCreateSection)(PHANDLE, ACCESS_MASK, PVOID,
	PLARGE_INTEGER, ULONG, ULONG, HANDLE);
typedef NTSTATUS(NTAPI* PFN_NtMapViewOfSection)(HANDLE, HANDLE, PVOID*, ULONG_PTR,
	SIZE_T, PLARGE_INTEGER, PSIZE_T, ULONG, ULONG, ULONG);
typedef NTSTATUS(NTAPI* PFN_NtUnmapViewOfSection)(HANDLE, PVOID);
typedef NTSTATUS(NTAPI* PFN_NtWriteVirtualMemory)(HANDLE, PVOID, PVOID, SIZE_T, PSIZE_T);
typedef NTSTATUS(NTAPI* PFN_NtQueryInformationProcess)(HANDLE, ULONG, PVOID, ULONG, PULONG);

static PFN_NtCreateSection            pNtCreateSection = nullptr;
static PFN_NtMapViewOfSection         pNtMapViewOfSection = nullptr;
static PFN_NtUnmapViewOfSection       pNtUnmapViewOfSection = nullptr;
static PFN_NtWriteVirtualMemory       pNtWriteVirtualMemory = nullptr;
static PFN_NtQueryInformationProcess  pNtQueryInformationProcess = nullptr;

static bool bind_ntdll()
{
	const HMODULE nt = ::GetModuleHandleW(L"ntdll.dll");
	if (!nt) { bad("GetModuleHandleW(ntdll.dll) 失败"); return false; }

	pNtCreateSection = (PFN_NtCreateSection)::GetProcAddress(nt, "NtCreateSection");
	pNtMapViewOfSection = (PFN_NtMapViewOfSection)::GetProcAddress(nt, "NtMapViewOfSection");
	pNtUnmapViewOfSection = (PFN_NtUnmapViewOfSection)::GetProcAddress(nt, "NtUnmapViewOfSection");
	pNtWriteVirtualMemory = (PFN_NtWriteVirtualMemory)::GetProcAddress(nt, "NtWriteVirtualMemory");
	pNtQueryInformationProcess = (PFN_NtQueryInformationProcess)::GetProcAddress(nt, "NtQueryInformationProcess");

	return pNtCreateSection && pNtMapViewOfSection && pNtUnmapViewOfSection &&
	       pNtWriteVirtualMemory && pNtQueryInformationProcess;
}

// ---------------- 完整性级别 ----------------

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

// ---------------- 远程只读内存读取 ----------------

static bool read_remote(HANDLE proc, ULONGLONG addr, void* buf, SIZE_T size)
{
	SIZE_T got = 0;
	if (::ReadProcessMemory(proc, (LPCVOID)(ULONG_PTR)addr, buf, size, &got) && got == size)
		return true;

	// ReadProcessMemory 失败时退回 NtReadVirtualMemory 风格：用 ReadProcessMemory 的
	// 替代路径没有意义（同一内核路径），这里只报告部分读取结果。
	return false;
}

// ---------------- 远程 Ldr 枚举 ----------------

// 由 x64 LDR_DATA_TABLE_ENTRY 布局手工解析（与 SDK 版本解耦，避免结构体偏移漂移）。
//
// x64 PEB_LDR_DATA：
//   +0x10 InLoadOrderModuleList
//   +0x20 InMemoryOrderModuleList
//   +0x30 InInitializationOrderModuleList
// x64 LDR_DATA_TABLE_ENTRY：
//   +0x00 InLoadOrderLinks        <- 本探针走这条，回推用 -0x00
//   +0x10 InMemoryOrderLinks
//   +0x20 InInitializationOrderLinks
//   +0x30 DllBase
//   +0x38 EntryPoint
//   +0x40 SizeOfImage
//   +0x48 FullDllName  (UNICODE_STRING)
//   +0x58 BaseDllName  (UNICODE_STRING)
//
// 【2026-12-04 修正】早前版本从 ldr+0x10（InLoadOrder）取链表，
// 却按 InMemoryOrder 的 -0x10 回推结构体，导致所有字段整体偏移 0x10：
// DllBase 被读成 InInitializationOrderLinks.Flink（堆地址），
// 名字因为读到了 FullDllName 再取 basename 而"看起来正确"——
// 这是个典型自证偏差，由 --self 自检（与 GetModuleHandleW 对照）暴露。.
static bool wide_equal_ci(const wchar_t* a, const wchar_t* b)
{
	return ::CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL;
}

struct ModEntry {
	std::wstring name;
	ULONGLONG    base = 0;
	ULONGLONG    entry = 0;
	ULONG        size = 0;
};

static bool enum_remote_modules(HANDLE proc, std::vector<ModEntry>& out, ULONGLONG& ldrOut)
{
	out.clear();
	ldrOut = 0;

	// 1. 取目标 PEB
	PROCESS_BASIC_INFORMATION pbi{};
	ULONG ret = 0;
	NTSTATUS st = pNtQueryInformationProcess(proc, 0 /*ProcessBasicInformation*/,
		&pbi, sizeof(pbi), &ret);
	if (!NT_SUCCESS(st) || !pbi.PebBaseAddress) {
		bad("NtQueryInformationProcess 失败, status=0x%08lX", (unsigned long)st);
		return false;
	}
	const ULONGLONG peb = (ULONGLONG)(ULONG_PTR)pbi.PebBaseAddress;

	// 2. PEB->Ldr (x64 偏移 0x18)
	ULONGLONG ldr = 0;
	if (!read_remote(proc, peb + 0x18, &ldr, sizeof(ldr)) || !ldr) {
		bad("读取 PEB->Ldr 失败 @ 0x%llX", peb + 0x18);
		return false;
	}
	ldrOut = ldr;

	// 3. Ldr->InLoadOrderModuleList (偏移 0x10)，循环双向链表
	ULONGLONG head = ldr + 0x10;
	ULONGLONG cur = 0;
	if (!read_remote(proc, head, &cur, sizeof(cur)) || !cur || cur == head) {
		bad("读取 InLoadOrderModuleList 失败 @ 0x%llX", head);
		return false;
	}

	for (int i = 0; i < 512; ++i) {
		if (cur == head) break;

		// InLoadOrderLinks 是结构体第一个字段，链表项地址即结构体基址。
		const ULONGLONG entry = cur;

		ULONGLONG dllBase = 0, entryPoint = 0;
		ULONG sizeOfImage = 0;
		struct { USHORT len, maxlen; ULONG pad; ULONGLONG buf; } usName{};

		if (!read_remote(proc, entry + 0x30, &dllBase, sizeof(dllBase))) break;
		if (!read_remote(proc, entry + 0x38, &entryPoint, sizeof(entryPoint))) break;
		if (!read_remote(proc, entry + 0x40, &sizeOfImage, sizeof(sizeOfImage))) break;
		if (!read_remote(proc, entry + 0x58, &usName, sizeof(usName))) break;

		ModEntry me;
		me.base = dllBase;
		me.entry = entryPoint;
		me.size = sizeOfImage;

		if (usName.buf && usName.len && usName.len < 1024) {
			wchar_t name[520]{};
			const SIZE_T bytes = (usName.len < sizeof(name) - sizeof(wchar_t))
				? usName.len : sizeof(name) - sizeof(wchar_t);
			if (read_remote(proc, usName.buf, name, bytes))
				me.name = name;
		}
		out.push_back(me);

		ULONGLONG next = 0;
		if (!read_remote(proc, cur, &next, sizeof(next)) || !next) break;
		cur = next;
	}

	return !out.empty();
}

static bool remote_module_present(HANDLE proc, const wchar_t* leaf)
{
	std::vector<ModEntry> mods;
	ULONGLONG ldr = 0;
	if (!enum_remote_modules(proc, mods, ldr)) return false;
	for (const auto& m : mods) {
		const wchar_t* slash = ::wcsrchr(m.name.c_str(), L'\\');
		const wchar_t* nm = slash ? slash + 1 : m.name.c_str();
		if (wide_equal_ci(nm, leaf)) return true;
	}
	return false;
}

// 在远程模块里找导出函数地址（只读解析 PE 导出表）。
static ULONGLONG remote_export(HANDLE proc, ULONGLONG moduleBase, const char* funcName)
{
	IMAGE_DOS_HEADER dos{};
	if (!read_remote(proc, moduleBase, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE)
		return 0;

	IMAGE_NT_HEADERS64 nth{};
	if (!read_remote(proc, moduleBase + dos.e_lfanew, &nth, sizeof(nth)))
		return 0;
	if (nth.Signature != IMAGE_NT_SIGNATURE)
		return 0;

	const auto& dir = nth.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
	if (!dir.VirtualAddress || !dir.Size)
		return 0;

	const ULONGLONG expBase = moduleBase + dir.VirtualAddress;
	IMAGE_EXPORT_DIRECTORY exp{};
	if (!read_remote(proc, expBase, &exp, sizeof(exp)))
		return 0;

	if (!exp.NumberOfNames || !exp.AddressOfNames || !exp.AddressOfNameOrdinals ||
	    !exp.AddressOfFunctions)
		return 0;

	for (DWORD i = 0; i < exp.NumberOfNames; ++i) {
		DWORD nameRva = 0;
		if (!read_remote(proc, moduleBase + exp.AddressOfNames + i * 4, &nameRva, 4))
			return 0;
		char name[128]{};
		if (!read_remote(proc, moduleBase + nameRva, name, sizeof(name) - 1))
			continue;
		if (std::strcmp(name, funcName) != 0)
			continue;

		WORD ord = 0;
		if (!read_remote(proc, moduleBase + exp.AddressOfNameOrdinals + i * 2, &ord, 2))
			return 0;
		DWORD funcRva = 0;
		if (!read_remote(proc, moduleBase + exp.AddressOfFunctions + (DWORD)ord * 4, &funcRva, 4))
			return 0;
		if (!funcRva) return 0;
		return moduleBase + funcRva;
	}
	return 0;
}

// ---------------- 主流程 ----------------

static std::wstring temp_dir()
{
	wchar_t dir[MAX_PATH]{};
	::GetTempPathW(MAX_PATH, dir);
	return dir;
}

static bool write_payload_file(const std::wstring& path, const std::wstring& dllPath)
{
	// 目标：文件头部放宽字符 DLL 路径（含结尾 NUL），补零到 4096 字节。
	std::vector<BYTE> buf(4096, 0);
	const SIZE_T bytes = (dllPath.size() + 1) * sizeof(wchar_t);
	if (bytes > buf.size()) return false;
	std::memcpy(buf.data(), dllPath.c_str(), bytes);

	HANDLE f = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
		CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (f == INVALID_HANDLE_VALUE) return false;

	DWORD written = 0;
	const BOOL w = ::WriteFile(f, buf.data(), (DWORD)buf.size(), &written, nullptr);
	::FlushFileBuffers(f);
	::CloseHandle(f);
	return w && written == buf.size();
}

int wmain(int argc, wchar_t** argv)
{
	::SetConsoleOutputCP(CP_UTF8);

	DWORD pid = 0;
	const WCHAR* dllArg = nullptr;
	for (int i = 1; i < argc; ++i) {
		if (!::wcscmp(argv[i], L"--pid") && i + 1 < argc) pid = (DWORD)_wtoi(argv[++i]);
		else if (!::wcscmp(argv[i], L"--dll") && i + 1 < argc) dllArg = argv[++i];
	}
	bool selfTest = false;
	if (!pid) {
		// 自检模式：把自己当目标，验证整条链路没有实现缺陷。
		// 这只能证明探针本身可用，不能推出任何关于游戏/ACE 的结论。
		pid = ::GetCurrentProcessId();
		selfTest = true;
	}

	// 默认用 2 依赖的最小探针 DLL（判据最干净）
	std::wstring dllPath;
	if (dllArg) {
		dllPath = dllArg;
	} else {
		wchar_t exe[MAX_PATH]{};
		::GetModuleFileNameW(nullptr, exe, MAX_PATH);
		std::wstring dir(exe);
		const size_t pos = dir.find_last_of(L'\\');
		if (pos != std::wstring::npos) dir = dir.substr(0, pos + 1);
		dllPath = dir + L"hookprobe.dll";
	}

	wchar_t full[MAX_PATH]{};
	::GetFullPathNameW(dllPath.c_str(), MAX_PATH, full, nullptr);
	dllPath = full;

	// 落盘日志
	{
		wchar_t logPath[MAX_PATH]{};
		::swprintf_s(logPath, L"%lsmapview_probe_%lu.log", temp_dir().c_str(), pid);
		::_wfopen_s(&g_log, logPath, L"w");
	}

	L("===== Section 映射注入探针（NtMapViewOfSection 路线）=====");
	if (selfTest)
		L("*** 自检模式：目标 = 本进程。只证明探针实现无缺陷，不证明游戏行为 ***");
	L("目标 pid : %lu", pid);
	L("载荷 DLL : %ls", dllPath.c_str());

	if (!bind_ntdll()) {
		bad("ntdll 导出绑定失败");
		return 1;
	}

	if (::GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
		bad("找不到载荷 DLL: %ls", dllPath.c_str());
		return 1;
	}

	const int selfIl = integrity_of(::GetCurrentProcess());
	L("调用方 IL: %d (%s)", selfIl, il_name(selfIl));

	// ---- 阶段 0：拿句柄 ----
	const HANDLE h = ::OpenProcess(
		PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ |
		PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | SYNCHRONIZE,
		FALSE, pid);
	if (!h) {
		bad("OpenProcess 失败, Win32=%lu", ::GetLastError());
		return 2;
	}
	const int targetIl = integrity_of(h);
	L("目标   IL: %d (%s)", targetIl, il_name(targetIl));
	ok("OpenProcess(VM_OP|VM_WRITE|VM_READ|CREATE_THREAD|QUERY) 成功");

	// ---- 阶段 1：只读枚举目标模块（给出 U-1 的答案，不受 EnumProcessModulesEx 限制）----
	{
		std::vector<ModEntry> mods;
		ULONGLONG ldr = 0;
		if (enum_remote_modules(h, mods, ldr)) {
			ok("远程 PEB/Ldr 可达: PEB 解析成功, Ldr=0x%llX, 模块数=%zu", ldr, mods.size());
			for (size_t i = 0; i < mods.size() && i < 12; ++i) {
				const wchar_t* slash = ::wcsrchr(mods[i].name.c_str(), L'\\');
				note("  [%02zu] 0x%llX  %ls", i, mods[i].base,
					slash ? slash + 1 : mods[i].name.c_str());
			}
			if (mods.size() > 12)
				note("  ...（共 %zu 个，仅列前 12）", mods.size());

			if (selfTest) {
				// 自检对照：本进程里解析出来的基址必须等于 GetModuleHandleW 的结果。
				// 这一步专门用来抓"解析偏移错误但名字恰好看起来对"的自证偏差。
				int checked = 0, mismatch = 0;
				for (const auto& m : mods) {
					const wchar_t* s = ::wcsrchr(m.name.c_str(), L'\\');
					const wchar_t* nm = s ? s + 1 : m.name.c_str();
					if (!nm || !*nm) continue;
					const HMODULE real = ::GetModuleHandleW(nm);
					if (!real) continue;
					++checked;
					if ((ULONGLONG)(ULONG_PTR)real != m.base) {
						++mismatch;
						bad("自检对照不一致: %ls 解析=0x%llX 实际=0x%llX",
							nm, m.base, (ULONGLONG)(ULONG_PTR)real);
					}
				}
				if (checked && !mismatch)
					ok("自检对照通过: %d 个模块的 DllBase 与 GetModuleHandleW 完全一致", checked);
				else if (!checked)
					bad("自检对照未执行（没有可比对的模块）");
			}


			const wchar_t* leaf = ::wcsrchr(dllPath.c_str(), L'\\');
			leaf = leaf ? leaf + 1 : dllPath.c_str();
			bool found = false;
			ULONGLONG r3nzBase = 0;
			for (const auto& m : mods) {
				const wchar_t* s = ::wcsrchr(m.name.c_str(), L'\\');
				const wchar_t* nm = s ? s + 1 : m.name.c_str();
				if (wide_equal_ci(nm, leaf)) found = true;
				if (wide_equal_ci(nm, L"R3nzSkin.dll")) r3nzBase = m.base;
			}
			L("[判据] 目标加载列表里 %ls: %ls", leaf, found ? "已存在" : "不存在（预期，尚未注入）");
			L("[判据] 目标加载列表里 R3nzSkin.dll: %ls",
				r3nzBase ? "已存在（历史注入残留？）" : "不存在");
		} else {
			note("远程 PEB 解析失败 —— 后续阶段仍会尝试，不影响 section 判据");
		}
	}

	// ---- 阶段 2：解析目标 kernel32!LoadLibraryW（纯只读）----
	ULONGLONG remoteLoadLibrary = 0;
	{
		std::vector<ModEntry> mods;
		ULONGLONG ldr = 0;
		if (enum_remote_modules(h, mods, ldr)) {
			ULONGLONG k32 = 0;
			for (const auto& m : mods) {
				const wchar_t* s = ::wcsrchr(m.name.c_str(), L'\\');
				const wchar_t* nm = s ? s + 1 : m.name.c_str();
				if (wide_equal_ci(nm, L"kernel32.dll")) { k32 = m.base; break; }
			}
			if (k32) {
				L("目标 kernel32 基址 = 0x%llX", k32);
				remoteLoadLibrary = remote_export(h, k32, "LoadLibraryW");
				if (remoteLoadLibrary)
					ok("目标 kernel32!LoadLibraryW = 0x%llX", remoteLoadLibrary);
				else
					bad("远程解析 LoadLibraryW 导出失败");
			} else {
				bad("远程模块列表里没找到 kernel32.dll");
			}
		}
	}

	// ---- 阶段 3：NtCreateSection（文件支撑，SEC_COMMIT, PAGE_READWRITE）----
	const std::wstring payloadFile = temp_dir() + L"r3nz_mapview_payload.bin";
	if (!write_payload_file(payloadFile, dllPath)) {
		bad("写载荷文件失败: %ls", payloadFile.c_str());
		return 4;
	}
	note("载荷文件: %ls (%d 字节)", payloadFile.c_str(), 4096);

	const HANDLE hf = ::CreateFileW(payloadFile.c_str(), GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hf == INVALID_HANDLE_VALUE) {
		bad("打开载荷文件失败, Win32=%lu", ::GetLastError());
		return 4;
	}

	HANDLE hSecData = nullptr;
	NTSTATUS st = pNtCreateSection(&hSecData, SECTION_ALL_ACCESS, nullptr, nullptr,
		PAGE_READWRITE, SEC_COMMIT, hf);
	::CloseHandle(hf);
	if (!NT_SUCCESS(st)) {
		bad("NtCreateSection(SEC_COMMIT 文件支撑) 失败, status=0x%08lX => section 原语被拦",
			(unsigned long)st);
		return 4;
	}
	ok("NtCreateSection(SEC_COMMIT, 文件支撑, PAGE_READWRITE) 成功");

	// ---- 阶段 4：NtMapViewOfSection 映射进目标（关键判据）----
	void* remoteBase = nullptr;
	SIZE_T viewSize = 0;
	st = pNtMapViewOfSection(hSecData, h, &remoteBase, 0, 0, nullptr, &viewSize,
		2 /*ViewUnmap*/, 0, PAGE_READWRITE);
	if (!NT_SUCCESS(st) || !remoteBase) {
		bad("NtMapViewOfSection 失败, status=0x%08lX => ACE 覆盖 section 映射",
			(unsigned long)st);
		::CloseHandle(hSecData);
		return 5;
	}
	ok("NtMapViewOfSection 成功: 目标内基址=0x%p, ViewSize=%zu", remoteBase, (size_t)viewSize);

	// ---- 阶段 5：读回验证映射内容确实是我们的载荷 ----
	{
		wchar_t probe[MAX_PATH]{};
		if (read_remote(h, (ULONGLONG)(ULONG_PTR)remoteBase, probe, sizeof(probe) - sizeof(wchar_t))) {
			probe[MAX_PATH - 1] = L'\0';
			if (wide_equal_ci(probe, dllPath.c_str()))
				ok("读回校验通过: 目标内字符串 == 载荷 DLL 路径");
			else
				bad("读回校验不一致: 目标内读到 \"%ls\"", probe);
		} else {
			bad("读回映射内容失败, Win32=%lu", ::GetLastError());
		}
	}

	// ---- 阶段 6：CreateRemoteThread(目标 LoadLibraryW, param=映射基址) ----
	bool loaded = false;
	if (!remoteLoadLibrary) {
		bad("没有可用的远程 LoadLibraryW 地址，跳过执行阶段");
	} else {
		const HANDLE rt = ::CreateRemoteThread(h, nullptr, 0,
			(LPTHREAD_START_ROUTINE)(ULONG_PTR)remoteLoadLibrary, remoteBase, 0, nullptr);
		if (!rt) {
			bad("CreateRemoteThread 失败, Win32=%lu => 执行原语被拦", ::GetLastError());
		} else {
			ok("CreateRemoteThread 提交成功");
			const DWORD w = ::WaitForSingleObject(rt, 15000);
			if (w != WAIT_OBJECT_0) {
				bad("远程线程 15 秒内未结束 (wait=%lu)", w);
			} else {
				DWORD code = 0;
				::GetExitCodeThread(rt, &code);
				L("[结果] 远程 LoadLibraryW 返回 = 0x%lX", code);
				if (code) {
					ok("远程 LoadLibraryW 返回非零 —— DLL 已在目标内加载");
					loaded = true;
				} else {
					bad("远程 LoadLibraryW 返回 NULL —— 加载被拒或 DLL 自身加载失败");
				}
			}
			::CloseHandle(rt);
		}
	}

	// ---- 阶段 7：交叉验证（不依赖线程返回值）----
	{
		const wchar_t* leaf = ::wcsrchr(dllPath.c_str(), L'\\');
		leaf = leaf ? leaf + 1 : dllPath.c_str();

		if (remote_module_present(h, leaf)) {
			ok("交叉验证 1：目标加载列表里出现 %ls", leaf);
			loaded = true;
		} else {
			note("交叉验证 1：目标加载列表里没有 %ls", leaf);
		}

		// DLL 自己写的心跳（hookprobe.dll 会在 DllMain 里写这个文件）
		wchar_t hbPath[MAX_PATH]{};
		::swprintf_s(hbPath, L"%lsr3nz_probe_attach_%lu.log", temp_dir().c_str(), pid);
		if (::GetFileAttributesW(hbPath) != INVALID_FILE_ATTRIBUTES) {
			ok("交叉验证 2：DLL 心跳文件已生成 -> %ls", hbPath);
			loaded = true;
		} else {
			note("交叉验证 2：DLL 心跳文件不存在 -> %ls", hbPath);
		}
	}

	// ---- 阶段 8：附带的写原语探测（reflective loader 需要它）----
	{
		BYTE marker[16] = { 'R','3','N','Z','M','A','P','V','I','E','W','O','K',0,0,0 };
		SIZE_T wrote = 0;
		const NTSTATUS ws = pNtWriteVirtualMemory(h, (PVOID)((BYTE*)remoteBase + 0x800),
			marker, sizeof(marker), &wrote);
		if (NT_SUCCESS(ws)) {
			BYTE back[16]{};
			if (read_remote(h, (ULONGLONG)(ULONG_PTR)remoteBase + 0x800, back, sizeof(back))
			    && !std::memcmp(back, marker, sizeof(marker)))
				ok("NtWriteVirtualMemory 到映射区成功并可读回（手动映射可行）");
			else
				note("NtWriteVirtualMemory 成功但读回不一致");
		} else {
			note("NtWriteVirtualMemory 失败, status=0x%08lX（手动映射需另找出路）",
				(unsigned long)ws);
		}
	}

	// ---- 阶段 9：附加探测 —— SEC_IMAGE 映射（手动映射路线的能力前提）----
	{
		const HANDLE hf2 = ::CreateFileW(dllPath.c_str(), GENERIC_READ,
			FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hf2 != INVALID_HANDLE_VALUE) {
			HANDLE hSecImg = nullptr;
			NTSTATUS s2 = pNtCreateSection(&hSecImg, SECTION_ALL_ACCESS, nullptr, nullptr,
				PAGE_READONLY, SEC_IMAGE, hf2);
			::CloseHandle(hf2);
			if (NT_SUCCESS(s2)) {
				void* imgBase = nullptr;
				SIZE_T imgSize = 0;
				NTSTATUS s3 = pNtMapViewOfSection(hSecImg, h, &imgBase, 0, 0, nullptr,
					&imgSize, 2, 0, PAGE_READONLY);
				if (NT_SUCCESS(s3) && imgBase) {
					ok("SEC_IMAGE 映射进目标成功 @ 0x%p（未执行 DllMain，仅能力探测）", imgBase);
					pNtUnmapViewOfSection(h, imgBase);
				} else {
					note("SEC_IMAGE 的 NtMapViewOfSection 失败, status=0x%08lX", (unsigned long)s3);
				}
				::CloseHandle(hSecImg);
			} else {
				note("SEC_IMAGE 的 NtCreateSection 失败, status=0x%08lX", (unsigned long)s2);
			}
		}
	}

	// ---- 收尾 ----
	if (remoteBase) {
		const NTSTATUS us = pNtUnmapViewOfSection(h, remoteBase);
		note("卸载映射 status=0x%08lX", (unsigned long)us);
	}
	::CloseHandle(hSecData);
	::CloseHandle(h);

	L("");
	if (loaded) {
		L("===== 结论：section 映射注入链路**可用** —— DLL 已进入目标进程 =====");
		return 0;
	}
	L("===== 结论：映射成功但 DLL 未进入目标进程（执行阶段被拦） =====");
	return 3;
}
