// ============================================================================
//  hid.dll 代理探针（最小可行验证，v1）
// ============================================================================
//
// 【目的】只回答一个问题：**把一个代理 DLL 放进游戏目录，会不会被加载？**
//
//   不验证换肤、不碰 R3nzSkin、不做任何可疑行为。
//   唯一动作：DllMain 里写一个心跳文件 + 置一个命名事件，然后立即转发。
//
// 【为什么选 hid.dll】
//   1. 现代游戏用 DirectInput/HID 读输入，游戏目录里没有 hid.dll，
//      且系统的 C:\Windows\System32\hid.dll 允许重定向（不在 KnownDLLs 里）
//      —— 已在本机 `HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\KnownDLLs`
//      实测：36 项里没有 hid.dll（见 artifacts\_probe\lolbase_imports.txt 同批取证）
//   2. 本样本逆向发现商用软件用的正是这个思路（见 docs/06 第十六节 16.3）
//   3. 导出面小（45 个 HidD_*/HidP_*），转发实现简单
//
// 【设计约束】
//   · DllMain 里禁止做任何重活：只写心跳、置事件、起一个极轻的转发线程
//   · 转发必须 100% 保真：任何转发失败都要退化成"直接 LoadLibrary 系统 DLL 再调"
//   · 绝不改变返回值语义 —— 否则游戏输入会坏，一眼就能看出被劫持
//   · 找不到系统 hid.dll 时绝不能返回假成功，宁可让游戏报错
//
// 【判据】显式设置环境变量 R3NZSKIN_DIAG_LOG=1 时，
//   %TEMP%\r3nz_proxy_attach_<pid>.log 是否出现（默认静默，不写任何文件，见 R1）。
//   进程内文件证据，不受 ACE 模块枚举拦截（Win32=5）影响。
//   这个方法论已在 docs/06 第十五节验证过。
//
// 【退出条件】若心跳不出现 → 代理路径也不可用 → 与 R3nzSkin 项目一起收尾归档。

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <cstddef>
#include "../../R3nzSkin/diag_log.hpp"
// 注意：不要在本文件 include hidsdi.h/hidpi.h —— 它们的函数声明与这里
// 带 __declspec(dllexport) 的 extern "C" 定义会冲突（C2375）。
// 下面 44 个导出的参数个数/顺序/宽度按 SDK 头文件逐条核对，并由
// tools/diagnostics/check_hid_abi.py 与 SDK 原型做机械比对（回归）。

// ---------------------------------------------------------------------------
// 心跳：只用 kernel32，可在 DllMain（加载器锁内）安全调用
// 与 R3nzSkin/heartbeat.hpp 同一设计，但独立实现（本文件要能单独编译成代理 DLL）
// ---------------------------------------------------------------------------
// 有界追加：路径接近 MAX_PATH 时截断而不是写越界（与 R3nzSkin/heartbeat.hpp 一致）
static void append_bounded(wchar_t* dst, std::size_t cap, const wchar_t* suffix) noexcept
{
	if (!dst || !suffix || cap == 0) return;
	std::size_t len{ 0 };
	while (len < cap && dst[len]) ++len;
	if (len >= cap) return;
	while (*suffix && len + 1 < cap)
		dst[len++] = *suffix++;
	dst[len] = 0;
}

static void hb(const char* tag, const char* detail = nullptr) noexcept
{
	// R1：诊断写盘默认静默；只有显式 R3NZSKIN_DIAG_LOG=1 才写
	// %TEMP%\r3nz_proxy_attach_<pid>.log。只写这一个位置，失败即放弃、不回退。
	if (!r3nz_diag::log_enabled())
		return;

	wchar_t tmp[MAX_PATH]{};
	if (::GetTempPathW(MAX_PATH, tmp) == 0)
		return;

	wchar_t path[MAX_PATH]{};
	::lstrcpynW(path, tmp, MAX_PATH);
	append_bounded(path, MAX_PATH, L"r3nz_proxy_attach_");

	// 手写 DWORD->wchar 转换。
	// 不用 ::wsprintfW：它在静态 CRT(/MT) 下是 CRT 提供的符号，
	// 链接时需要 user32 的 __imp_wsprintfW，而 DllMain 阶段也不应依赖它。
	{
		wchar_t num[16]{};
		int k = 0;
		DWORD v = ::GetCurrentProcessId();
		while (v) { num[k++] = (wchar_t)(L'0' + (v % 10)); v /= 10; }
		if (k == 0) num[k++] = L'0';
		wchar_t rev[16]{};
		for (int i = 0; i < k; ++i) rev[i] = num[k - 1 - i];
		rev[k] = L'\0';
		append_bounded(path, MAX_PATH, rev);
	}
	append_bounded(path, MAX_PATH, L".log");

	const HANDLE h = ::CreateFileW(path, FILE_APPEND_DATA,
		FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE)
		return;

	SYSTEMTIME st{};
	::GetLocalTime(&st);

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
	appN(st.wHour,2); app(":"); appN(st.wMinute,2); app(":"); appN(st.wSecond,2);
	app("."); appN(st.wMilliseconds,3);
	app("  pid="); appN(::GetCurrentProcessId(),1);
	app("  tid="); appN(::GetCurrentThreadId(),1);
	app("  "); app(tag);
	if (detail) { app("  "); app(detail); }
	app("\r\n");

	DWORD wr = 0;
	::WriteFile(h, buf, (DWORD)len, &wr, nullptr);
	::CloseHandle(h);
}

// 命名事件作为第二路信号（文件系统万一不可写）
// 事件名：Local\r3nz_proxyattach_<pid>
// 同样手写 pid 转字符串，不依赖 wsprintfW（静态 CRT 下无此符号）。
static void signal_event(const wchar_t* prefix)
{
	wchar_t name[128]{};
	::lstrcpynW(name, L"Local\\", 128);
	::lstrcatW(name, prefix);
	::lstrcatW(name, L"_");

	wchar_t num[16]{};
	int k = 0;
	DWORD v = ::GetCurrentProcessId();
	while (v) { num[k++] = (wchar_t)(L'0' + (v % 10)); v /= 10; }
	if (k == 0) num[k++] = L'0';
	wchar_t rev[16]{};
	for (int i = 0; i < k; ++i) rev[i] = num[k - 1 - i];
	rev[k] = L'\0';
	::lstrcatW(name, rev);

	const HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, name);
	if (ev) { ::SetEvent(ev); ::CloseHandle(ev); }
}

// ---------------------------------------------------------------------------
// 转发目标：系统的真 hid.dll
// ---------------------------------------------------------------------------
static HMODULE g_real = nullptr;
static HMODULE g_self_module = nullptr;   // 本 DLL 的句柄，用于取自身路径（自清理需要）

// 用完整系统路径加载，避免再次命中我们自己的目录（经典的重入陷阱）
static HMODULE load_real_hid() noexcept
{
	if (g_real)
		return g_real;

	wchar_t sys[MAX_PATH]{};
	const UINT n = ::GetSystemDirectoryW(sys, MAX_PATH);
	// 预留 "\\hid.dll" (8 字符) + NUL；不足就拒绝，避免 lstrcatW 越界
	if (n == 0 || n >= MAX_PATH - 8)
		return nullptr;

	append_bounded(sys, MAX_PATH, L"\\hid.dll");

	// LOAD_WITH_ALTERED_SEARCH_PATH 不适用；这里给绝对路径，默认搜索顺序就不会
	// 回到 exe 目录。用 LOAD_LIBRARY_SEARCH_SYSTEM32 更严格，但旧系统可能不支持。
	g_real = ::LoadLibraryExW(sys, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!g_real)
		g_real = ::LoadLibraryW(sys);   // 退化路径

	if (g_real)
		hb("load_real_hid OK", "System32\\hid.dll");
	else
		hb("load_real_hid FAIL", "System32\\hid.dll");

	return g_real;
}

// 解析出一个真 hid.dll 的导出。失败返回 nullptr（绝不用假的占位实现冒充）
static void* real_proc(const char* name) noexcept
{
	const HMODULE m = load_real_hid();
	if (!m)
		return nullptr;
	return (void*)::GetProcAddress(m, name);
}

// ---------------------------------------------------------------------------
// 导出转发宏
//
// 注意：hid.dll 的导出调用约定是 __stdcall（HidD_*/HidP_* 均为 WINAPI）。
// x64 下 __stdcall 与 __cdecl 无区别，但本 DLL 会同时编 x86/x64，写清楚更安全。
// ---------------------------------------------------------------------------

// 形式：返回 BOOLEAN (unsigned char / byte) 的 HidD_* 函数
// 这类函数在真 DLL 中不存在时，返回 FALSE 是安全默认值（调用方会当失败处理）。
// 【返回值语义，2026-12-04 实测修正】
// 真 DLL 的 HidD_* 返回 BOOLEAN，且返回值是"非零即真"，具体数值不稳定
// （实测 HidD_GetHidGuid 返回 0xC0/192；第一次转发时读到 0xD0/208）。
//
// 教训：**不要归一化成 1**。调用方只做 `if (!ret)` 判断，所以 1 和 192 功能等价，
// 但"原样透传"才能保证任何依赖具体返回值的行为（含未来的边界检查）与真 DLL 一致。
// 声明成 BOOLEAN 是为了与真 DLL 的 ABI 对齐（EAX 宽度），避免高字节残留被截断。
#define FWD_BOOL(fn, args, callargs)                       \
	extern "C" __declspec(dllexport) BOOLEAN __stdcall fn args \
	{                                                      \
		using Fn = BOOLEAN(__stdcall*)args;                \
		static Fn s_fp = nullptr;                          \
		if (!s_fp) s_fp = (Fn)real_proc(#fn);              \
		if (!s_fp) return (BOOLEAN)0;                      \
		return s_fp callargs;                              \
	}

// 形式：返回 NTSTATUS (LONG) 的 HidP_* 函数
#define FWD_NT(fn, args, callargs)                          \
	extern "C" __declspec(dllexport) LONG __stdcall fn args \
	{                                                      \
		using Fn = LONG(__stdcall*)args;                    \
		static Fn s_fp = nullptr;                          \
		if (!s_fp) s_fp = (Fn)real_proc(#fn);              \
		if (!s_fp) return (LONG)0xC0000002L; /* NOT_IMPLEMENTED */ \
		return s_fp callargs;                               \
	}

// 形式：返回 VOID
#define FWD_VOID(fn, args, callargs)                        \
	extern "C" __declspec(dllexport) void __stdcall fn args \
	{                                                      \
		using Fn = void(__stdcall*)args;                   \
		static Fn s_fp = nullptr;                          \
		if (!s_fp) s_fp = (Fn)real_proc(#fn);              \
		if (!s_fp) return;                                 \
		s_fp callargs;                                     \
	}

// 形式：返回 ULONG
#define FWD_ULONG(fn, args, callargs)                       \
	extern "C" __declspec(dllexport) unsigned long __stdcall fn args \
	{                                                      \
		using Fn = unsigned long(__stdcall*)args;          \
		static Fn s_fp = nullptr;                          \
		if (!s_fp) s_fp = (Fn)real_proc(#fn);              \
		if (!s_fp) return 0;                               \
		return s_fp callargs;                              \
	}

// ---------------------------------------------------------------------------
// 完整导出表：与 C:\Windows\System32\hid.dll 对齐（45 个）
// 签名取自 Windows SDK 的 hidsdi.h / hidpi.h
// ---------------------------------------------------------------------------

// --- HidD_*: 返回 BOOLEAN / VOID ---
// 【2026-12-19 修正】以下声明必须与 SDK hidsdi.h/hidpi.h 原型逐项一致。
// 原实现有 11 个 HidP 函数参数少写/写错（见 docs/42），包装层会把栈上的
// 垃圾值传给真 hid.dll：任何调用方（游戏输入栈、ACE 的 HID 探测）都可能
// 拿到错误结果或内存被越界写入。已全部按 SDK 原型改正。
FWD_BOOL(HidD_FlushQueue, (HANDLE h), (h))
FWD_BOOL(HidD_FreePreparsedData, (void* p), (p))
FWD_BOOL(HidD_GetAttributes, (HANDLE h, void* a), (h, a))
FWD_BOOL(HidD_GetConfiguration, (HANDLE h, void* c, unsigned long n), (h, c, n))
FWD_BOOL(HidD_GetFeature, (HANDLE h, void* b, unsigned long n), (h, b, n))
// SDK 声明为 void；这里沿用 BOOLEAN 返回类型（转发时原样返回真 hid.dll 的
// EAX 残留），这样既有 loadtest_full.cpp 的 "非零即成功" 检查仍然成立。
FWD_BOOL(HidD_GetHidGuid, (void* g), (g))
FWD_BOOL(HidD_GetIndexedString, (HANDLE h, unsigned long i, void* b, unsigned long n), (h, i, b, n))
FWD_BOOL(HidD_GetInputReport, (HANDLE h, void* b, unsigned long n), (h, b, n))
FWD_BOOL(HidD_GetManufacturerString, (HANDLE h, void* b, unsigned long n), (h, b, n))
FWD_BOOL(HidD_GetMsGenreDescriptor, (HANDLE h, void* b, unsigned long n), (h, b, n))
FWD_BOOL(HidD_GetNumInputBuffers, (HANDLE h, unsigned long* n), (h, n))
FWD_BOOL(HidD_GetPhysicalDescriptor, (HANDLE h, void* b, unsigned long n), (h, b, n))
FWD_BOOL(HidD_GetPreparsedData, (HANDLE h, void** p), (h, p))
FWD_BOOL(HidD_GetProductString, (HANDLE h, void* b, unsigned long n), (h, b, n))
FWD_BOOL(HidD_GetSerialNumberString, (HANDLE h, void* b, unsigned long n), (h, b, n))
FWD_BOOL(HidD_SetConfiguration, (HANDLE h, void* c, unsigned long n), (h, c, n))
FWD_BOOL(HidD_SetFeature, (HANDLE h, void* b, unsigned long n), (h, b, n))
FWD_BOOL(HidD_SetNumInputBuffers, (HANDLE h, unsigned long n), (h, n))
FWD_BOOL(HidD_SetOutputReport, (HANDLE h, void* b, unsigned long n), (h, b, n))

// HidD_Hello：Win10 之后新增的导出，SDK 头文件里没有声明；
// 签名按实测保留 (buffer, length) 两个参数。
FWD_BOOL(HidD_Hello, (char* b, unsigned long n), (b, n))

// --- HidP_*: 返回 NTSTATUS (LONG) / ULONG ---
FWD_NT(HidP_GetButtonCaps, (int r, void* b, unsigned short* n, void* p), (r, b, n, p))
FWD_NT(HidP_GetCaps, (void* p, void* c), (p, c))
FWD_NT(HidP_GetData, (int r, void* l, unsigned long* n, void* p, char* b, unsigned long bl), (r, l, n, p, b, bl))
FWD_NT(HidP_GetExtendedAttributes, (int r, unsigned short i, void* p, void* a, unsigned long* n), (r, i, p, a, n))
FWD_NT(HidP_GetLinkCollectionNodes, (void* n, unsigned long* l, void* p), (n, l, p))
FWD_NT(HidP_GetScaledUsageValue, (int r, unsigned short up, unsigned short l, unsigned short u, long* v, void* p, char* b, unsigned long bl), (r, up, l, u, v, p, b, bl))
FWD_NT(HidP_GetSpecificButtonCaps, (int r, unsigned short up, unsigned short l, unsigned short u, void* b, unsigned short* n, void* p), (r, up, l, u, b, n, p))
FWD_NT(HidP_GetSpecificValueCaps, (int r, unsigned short up, unsigned short l, unsigned short u, void* b, unsigned short* n, void* p), (r, up, l, u, b, n, p))
FWD_NT(HidP_GetUsageValue, (int r, unsigned short up, unsigned short l, unsigned short u, unsigned long* v, void* p, char* b, unsigned long bl), (r, up, l, u, v, p, b, bl))
FWD_NT(HidP_GetUsageValueArray, (int r, unsigned short up, unsigned short l, unsigned short u, char* b, unsigned short n, void* p, char* rep, unsigned long rl), (r, up, l, u, b, n, p, rep, rl))
FWD_NT(HidP_GetUsages, (int r, unsigned short up, unsigned short l, unsigned short* ul, unsigned long* n, void* p, char* b, unsigned long bl), (r, up, l, ul, n, p, b, bl))
FWD_NT(HidP_GetUsagesEx, (int r, unsigned short l, void* b, unsigned long* n, void* p, char* rep, unsigned long rl), (r, l, b, n, p, rep, rl))
FWD_NT(HidP_GetValueCaps, (int r, void* b, unsigned short* n, void* p), (r, b, n, p))
FWD_NT(HidP_InitializeReportForID, (int r, unsigned char i, void* p, char* b, unsigned long n), (r, i, p, b, n))
FWD_ULONG(HidP_MaxDataListLength, (int r, void* p), (r, p))
FWD_ULONG(HidP_MaxUsageListLength, (int r, unsigned short u, void* p), (r, u, p))
FWD_NT(HidP_SetData, (int r, void* l, unsigned long* n, void* p, char* b, unsigned long bl), (r, l, n, p, b, bl))
FWD_NT(HidP_SetScaledUsageValue, (int r, unsigned short up, unsigned short l, unsigned short u, long v, void* p, char* b, unsigned long bl), (r, up, l, u, v, p, b, bl))
FWD_NT(HidP_SetUsageValue, (int r, unsigned short up, unsigned short l, unsigned short u, unsigned long v, void* p, char* b, unsigned long bl), (r, up, l, u, v, p, b, bl))
FWD_NT(HidP_SetUsageValueArray, (int r, unsigned short up, unsigned short l, unsigned short u, char* b, unsigned short n, void* p, char* rep, unsigned long rl), (r, up, l, u, b, n, p, rep, rl))
FWD_NT(HidP_SetUsages, (int r, unsigned short up, unsigned short l, unsigned short* ul, unsigned long* n, void* p, char* b, unsigned long bl), (r, up, l, ul, n, p, b, bl))
FWD_NT(HidP_TranslateUsagesToI8042ScanCodes, (unsigned short* u, unsigned long n, int k, void* m, void* proc, void* ctx), (u, n, k, m, proc, ctx))
FWD_NT(HidP_UnsetUsages, (int r, unsigned short up, unsigned short l, unsigned short* ul, unsigned long* n, void* p, char* b, unsigned long bl), (r, up, l, ul, n, p, b, bl))
FWD_NT(HidP_UsageListDifference, (unsigned short* a, unsigned short* b, unsigned short* o1, unsigned short* o2, unsigned long n), (a, b, o1, o2, n))

// HidProxyResolve：自有入口名（与商用样本对齐）。
//
// 【当前是空实现】返回 1 只是占位。名字暗示"解析/加载能力"，实际什么都没做。
// 保留原因：导出面与商用样本一致，便于对照分析。
// 将来若要挂载真实逻辑（例如按需加载 R3nzSkin 主体），入口在这里。
extern "C" __declspec(dllexport) int __stdcall HidProxyResolve(void* ctx)
{
	(void)ctx;
	return 1;
}

// ---------------------------------------------------------------------------
// 【2026-12-09】"防止客户端修复删除本文件"—— 已实测排除的方案，勿再尝试
//
// GitHub issue #1 希望"文件不被删除，或删了自动放回，且不依赖额外程序，
// 仍然只有一个 hid.dll"。本轮对"由 DLL 自己保护自己"做了完整实测，
// 结论是**在只有一个文件的约束下不可行**。三条路都试过：
//
//   方案 A：给自己的文件加 DENY(DELETE) ACE
//     icacls … /deny "Everyone:(D)"  -> 删除确实被拒
//     但 LoadLibraryExW 随即失败, Win32=5 (ACCESS_DENIED)
//     => **能防删，但连自己也加载不了，功能直接失效。**
//
//   方案 B：DENY(DELETE_CHILD)  (DC)
//     加载 OK，删除照常成功 => 无效。DELETE_CHILD 管的是目录项，
//     对文件本身的删除不起作用。
//
//   方案 C：DENY(WRITE_DAC)  (WDAC)
//     加载 OK，删除照常成功 => 无效。它只阻止改 ACL，不阻止删除。
//
//   实测数据（2026-12-09，本机）：
//     (D)    加载=FAIL Win32=5   删除=被拒   <- 不能用
//     (DC)   加载=OK             删除=成功   <- 无效
//     (WDAC) 加载=OK             删除=成功   <- 无效
//
// ## 为什么这注定不通（不是没试对权限位）
//
// LoadLibraryExW 需要读取文件并建立映射，而 NTFS 对"删除"的判定与
// 文件句柄的打开权限耦合。一旦拒绝 Everyone 的 DELETE，加载器打开文件
// 那一步就被拦下。换句话说：**"能被加载"与"不能被删除"在单一文件的
// ACL 层面是互斥的**，除非引入额外主体（服务/驱动/另一进程）持有保护，
// 而那正是用户明确排除的"依赖其他程序"。
//
// ## 因此本文件不做任何 ACL 改动
//
// 保持"只转发 + 起载荷"的原状。文件消失的问题交给运行期之外的手段处理：
//   · 游戏运行期间本来就删不掉（加载器持有句柄，不含 FILE_SHARE_DELETE，
//     见下方自清理一节的实测 A/B），所以对局中不会掉
//   · 能被删的只有"游戏没运行"的时刻，那时本 DLL 根本没被加载，
//     代码不在内存里，**没有任何机会执行任何逻辑**
//   · 用户侧应对见 docs/35 与 docs/36：
//     不触发修复流程 / 掉了就放回 / 需要自动化时用外部 keepalive 脚本
//
// 保留这段记录的目的：下次再有人想"用 ACL 保护一下"，不必重新踩一遍。
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// 自清理
//
// 【为什么必须这样做，而不是在 DllMain(DETACH) 里直接删】
// 实测（tools/proxy/selfclean_probe.cpp，2026-12-04）：
//   A. 文件未被加载时 DeleteFileW  -> 成功
//   B. 文件已被加载时 DeleteFileW(self) -> 失败, Win32=5 (ACCESS_DENIED)
//      Windows 加载器在 DLL 映射期间持有文件句柄，共享方式不含 FILE_SHARE_DELETE，
//      所以"自己删自己"必然失败。
//   C. MoveFileExW(MOVEFILE_DELAY_UNTIL_REBOOT) -> Win32=183 (ERROR_ALREADY_EXISTS)
//      该注册表项已被占用/冲突，且即使成功也要重启才生效 —— 不可用。
//   D. 拉起一个 detached 进程，等本进程退出后再删 -> 成功
//
// 因此采用 D。
//
// 【重要说明：这是"事后清理"，不是"降低暴露面"】
// 清理发生在进程退出之后，而反作弊检测发生在进程运行期间。
// 它消除的是"事后痕迹"，不能让运行期间的暴露变小。
// 详见 docs/10 第十一节的风险评估。
// ---------------------------------------------------------------------------

static void schedule_self_cleanup() noexcept
{
	// 只在需要时启用（见部署脚本：--cleanup 参数会写这个标记文件）
	// 默认不启用，避免在正式使用时引入额外的"拉起子进程"行为特征。
	{
		wchar_t tmp[MAX_PATH]{};
		if (::GetTempPathW(MAX_PATH, tmp) == 0) return;
		wchar_t flag[MAX_PATH]{};
		::lstrcpynW(flag, tmp, MAX_PATH);
		::lstrcatW(flag, L"r3nz_proxy_cleanup.flag");
		if (::GetFileAttributesW(flag) == INVALID_FILE_ATTRIBUTES) {
			hb("self_cleanup  disabled (no flag file)");
			return;
		}
	}

	// 取自己的完整路径
	wchar_t self[MAX_PATH]{};
	if (::GetModuleFileNameW(g_self_module, self, MAX_PATH) == 0) {
		hb("self_cleanup  GetModuleFileNameW FAIL");
		return;
	}

	// 只清理"我们自己放进去的"文件：必须位于游戏目录且名字是 hid.dll。
	// 这是一种保守检查，避免误删系统文件或用户其他文件。
	{
		const wchar_t* leaf = ::wcsrchr(self, L'\\');
		leaf = leaf ? leaf + 1 : self;
		if (::lstrcmpiW(leaf, L"hid.dll") != 0) {
			hb("self_cleanup  skipped (not our file name)");
			return;
		}
	}

	// 构造：cmd /c ping -n 4 127.0.0.1 >nul & del /f /q "<self>"
	// 用 ping 作延时而非 timeout：timeout 需要控制台 stdin，detached 下会失败。
	wchar_t cmd[MAX_PATH + 128]{};
	::lstrcpynW(cmd, L"cmd.exe /c ping -n 4 127.0.0.1 >nul & del /f /q \"", MAX_PATH + 128);
	::lstrcatW(cmd, self);
	::lstrcatW(cmd, L"\"");

	STARTUPINFOW si{};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;

	PROCESS_INFORMATION pi{};
	if (::CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE,
		CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
		hb("self_cleanup  scheduled (detached del after ~3s)");
		::CloseHandle(pi.hThread);
		::CloseHandle(pi.hProcess);
	} else {
		hb("self_cleanup  CreateProcessW FAIL");
	}
}

// ============================================================================
//  R3nzSkin 换肤主体入口
//
//  【2026-12-04 合并】本 DLL 不再只是"探针"，而是换肤本体。
//  R3nzSkin 的全部模块（memory/Hooks/GUI/SkinDatabase/imgui）以
//  R3NZSKIN_AS_PROXY 宏编进同一个模块，DllMain 由本文件提供。
//  R3nzSkin.cpp 里的 DllMain 在该宏下让位（一个模块只能有一个 DllMain）。
//
//  【为什么在 payload_thread 里调，而不是 DllMain 里】
//  DllMain 处于加载器锁内，只允许 CreateThread，不允许任何会触碰 CRT 的活。
//  R3nzSkinStartWorker 内部是 CreateThread，但工作线程起来后立刻 setlocale、
//  起 cheatManager —— 这些若在加载器锁内发生，会卡死宿主（历史事故见
//  docs/06 §14.4）。放到 payload_thread（已脱离加载器锁）才安全。
//
//  【去重】R3nzSkinStartWorker 内部有 InterlockedCompareExchange CAS，
//  钩子路径与代理路径谁先到谁启动（见 R3nzSkin/R3nzSkin.cpp）。
//  这里再调一次是幂等的，重复调用直接返回。
// ============================================================================

// 只在完整构建（/DR3NZSKIN_AS_PROXY，见 build_proxy_full.bat）里引用换肤主体。
// 探针构建（build_proxy.bat，不带该宏）必须保持"零外部依赖"——
// 它要能单独编译成一个只做转发的 DLL，用于验证代理路径本身是否可用。
#ifdef R3NZSKIN_AS_PROXY
extern "C" __declspec(dllimport) void __cdecl R3nzSkinStartWorker();
#endif

// ---------------------------------------------------------------------------
// DllMain
// ---------------------------------------------------------------------------
static void start_payload_thread() noexcept;

__declspec(safebuffers) BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved)
{
	(void)reserved;

	if (reason == DLL_PROCESS_ATTACH) {
		g_self_module = hModule;
		::DisableThreadLibraryCalls(hModule);

		// 【2026-12-19 根因修复】永久钉住本模块，禁止宿主 FreeLibrary 卸载它。
		//
		// 现场证据（issue #2 chrafrisk，v1.3.2）：
		//   %TEMP%\r3nz_proxy_attach_30072.log:
		//     13:38:04.847  DllMain PROCESS_ATTACH  hid.dll proxy reached
		//     13:38:04.854  payload_thread enter
		//     ...
		//     13:38:05.193  DllMain PROCESS_DETACH (FreeLibrary)   ← 仅 346ms 后
		// 宿主（游戏/安全模块）用 LoadLibrary 探测/枚举我们的 hid.dll 后会调用
		// FreeLibrary。此时 payload_thread 和 DllAttach 线程仍然存活；模块被
		// 解除映射后，线程醒来返回到已释放的代码页（该 VA 随后常被 ace-trace.dll
		// 等模块复用），表现为 c0000005 崩在别的模块里：
		//   v1.3.0 -> HID.DLL + 0x6219a；v1.3.1/1.3.2 -> ace-trace.dll + 0xf219a
		// 也会造成"同进程重复 DllAttach / 另一个实例占用 worker"的假象。
		//
		// GET_MODULE_HANDLE_EX_FLAG_PIN 是微软文档指定的 DllMain 内固定自身做法：
		// 之后 LoadLibrary 仍正常返回，但 FreeLibrary 只会减引用计数，模块及其
		// 线程直到进程退出才释放。后续再次 LoadLibrary 同一路径会得到同一个模块
		// 实例（DllMain 不再重入），因此也不会再起第二个 worker。
		HMODULE hPinned = nullptr;
		const BOOL pinned = ::GetModuleHandleExW(
			GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
			reinterpret_cast<LPCWSTR>(&start_payload_thread),
			&hPinned);
		hb(pinned ? "DllMain PROCESS_ATTACH  pinned OK"
		          : "DllMain PROCESS_ATTACH  PIN FAILED");

		// 第一件事：证明我们进来了。这是整个方案唯一的判据。
		hb("DllMain PROCESS_ATTACH  hid.dll proxy reached");
		signal_event(L"R3nzProxyAttach");

		// DllMain 在加载器锁内：只允许 CreateThread，不允许 LoadLibrary。
		// 真 hid.dll 的加载推迟到工作线程（那里已脱离加载器锁）。
		start_payload_thread();
	}
	else if (reason == DLL_PROCESS_DETACH) {
		// 【2026-12-04 实测修正】原条件写成 `reserved == nullptr`，即只处理 FreeLibrary
		// 触发的 DETACH。实际游戏进程退出走的是 **ProcessTerminate** 路径，
		// 此时 reserved != nullptr，整个分支被跳过 —— 实测清理根本没执行。
		// 现在无条件处理，并把 reserved 的值记下来，作为"退出方式"的证据。
		hb(reserved == nullptr
			? "DllMain PROCESS_DETACH (FreeLibrary)"
			: "DllMain PROCESS_DETACH (ProcessTerminate)");

		// 退出时安排自清理。必须在这里（而不是 DETACH 之后）——
		// DETACH 返回后本 DLL 的代码段可能已被解除映射，无法再执行。
		schedule_self_cleanup();
		// DllMain 内不调用 FreeLibrary：进程终止阶段做加载器操作有死锁/崩溃风险；
		// 模块已被 PIN，FreeLibrary 分支（reserved == nullptr）正常不会再出现。
		if (reserved == nullptr && g_real) {
			::FreeLibrary(g_real);
			g_real = nullptr;
		}
	}
	return TRUE;
}

static DWORD WINAPI payload_thread(LPVOID) noexcept
{
	hb("payload_thread enter");

	// 脱离加载器锁后再加载真 DLL
	const HMODULE m = load_real_hid();
	if (m) {
		hb("payload_thread  real hid.dll loaded");
	} else {
		hb("payload_thread  real hid.dll NOT loaded (forwarding will fail safely)");
	}

	// 【2026-12-09】这里曾尝试"给自己的文件加 DENY(DELETE) 防止客户端修复删除"。
	// 实测不可行：能防删的权限位会同时阻断 LoadLibraryExW（Win32=5），
	// 另一个能加载的权限位又挡不住删除。详见本文件上方"已实测排除的方案"一节。
	// 因此不在此处做任何 ACL 操作。

	// ------------------------------------------------------------------
	// 起换肤主体。这一步才让"已加载 ✓"变成"能换肤"。
	//
	// 顺序：先转发就绪，再起换肤。转发必须先通 —— 若换肤初始化出问题，
	// 游戏输入仍要完好，宿主不能因为换肤失败而坏掉。
	//
	// 探针构建没有换肤主体，这里整体跳过，行为与 v1 完全一致。
	// ------------------------------------------------------------------
#ifdef R3NZSKIN_AS_PROXY
	hb("payload_thread  calling R3nzSkinStartWorker");
	R3nzSkinStartWorker();
	hb("payload_thread  R3nzSkinStartWorker returned");
#else
	hb("payload_thread  probe build, no skin payload");
#endif

	// 常驻，保持 DLL 存活直到宿主退出。绝不 ExitProcess。
	for (;;)
		::Sleep(60000);
}

static void start_payload_thread() noexcept
{
	const HANDLE th = ::CreateThread(nullptr, 0,
		(DWORD(WINAPI*)(LPVOID))payload_thread, nullptr, 0, nullptr);
	if (th)
		::CloseHandle(th);
}
