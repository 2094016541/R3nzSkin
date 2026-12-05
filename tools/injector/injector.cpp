// R3nzSkin 注入器（纯 C++ 控制台版）
//
// 与上游 Injector 的区别：
//   1. 注入原语：VirtualAllocEx + WriteProcessMemory + NtCreateThreadEx
//      -> SetWindowsHookEx（线程级）
//      依据：实测发现外部 ReadProcessMemory 被 ACE 内核拦截(0xC0000022)，
//            而 SetWindowsHookEx 由系统把 DLL 映射进目标进程，无需跨进程读写。
//   2. 目标线程：发 WM_NULL 验证应答后才挂钩，避免挂到不泵消息的线程
//   3. DLL 路径：注册表 SOFTWARE\Tencent\LOL + WeGame 扫描兜底
//   4. 提权：检测非管理员则 ShellExecuteW(runas) 自动重启
//   5. 成功判据：等 DLL 侧握手事件，不以"挂钩返回成功"为准
//
// 用法：
//   R3nzSkin_Injector.exe                       自动找游戏并注入
//   R3nzSkin_Injector.exe --probe               只打印会选哪个目标，不注入
//   R3nzSkin_Injector.exe --dll <path>          指定 DLL 路径
//   R3nzSkin_Injector.exe --pid <n>             指定进程
//   R3nzSkin_Injector.exe --no-elevate          不自动提权

#include <Windows.h>
#include <conio.h>
#include <TlHelp32.h>
#include <Psapi.h>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

// ---- 配置 ----
static const wchar_t* kGameExe = L"League of Legends.exe";
static const wchar_t* kDllName = L"R3nzSkin.dll";

// DLL 侧导出的钩子回调名。DLL 必须导出该函数。
static const char* kHookProcName = "R3nzSkinHookProc";

// DLL 初始化完成后置位的命名事件（与 DLL 侧约定）
static const wchar_t* kHookedEventName = L"R3nzSkin_Hooked_v2";
static const wchar_t* kReadyEventName = L"R3nzSkin_Ready_v1";

// 重试
static constexpr int kMaxHookAttempts = 5;

// ---- 日志 ----
// 同时写控制台与 %TEMP%\r3nz_inj.log。
// 后者是必需的：用完提权重启后控制台可能一闪而过（甚至看不到），
// 只有落盘日志才能事后判断走到哪一步、为什么退出。
static FILE* g_logFile{ nullptr };

static void ensure_log()
{
	if (g_logFile)
		return;

	wchar_t tmp[MAX_PATH]{};
	if (!::GetTempPathW(MAX_PATH, tmp))
		return;

	std::wstring path{ tmp };
	path += L"r3nz_inj.log";
	::_wfopen_s(&g_logFile, path.c_str(), L"a");
}

static void logf(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	std::printf("skin ");
	std::vprintf(fmt, ap);
	std::printf("\n");
	std::fflush(stdout);
	va_end(ap);

	va_start(ap, fmt);
	ensure_log();
	if (g_logFile) {
		std::fprintf(g_logFile, "skin ");
		std::vfprintf(g_logFile, fmt, ap);
		std::fprintf(g_logFile, "\n");
		std::fflush(g_logFile);
	}
	va_end(ap);
}

static void loge(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	std::printf("skin 错误: ");
	std::vprintf(fmt, ap);
	std::printf("\n");
	std::fflush(stdout);
	va_end(ap);

	va_start(ap, fmt);
	ensure_log();
	if (g_logFile) {
		std::fprintf(g_logFile, "skin 错误: ");
		std::vfprintf(g_logFile, fmt, ap);
		std::fprintf(g_logFile, "\n");
		std::fflush(g_logFile);
	}
	va_end(ap);
}

// 关键节点额外记录，便于事后确认进程启动与参数
static void log_boot(int argc, wchar_t** argv)
{
	ensure_log();
	if (!g_logFile)
		return;

	SYSTEMTIME st{};
	::GetLocalTime(&st);
	std::fprintf(g_logFile,
		"\n===== %04d-%02d-%02d %02d:%02d:%02d  启动 =====\n",
		st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

	std::fprintf(g_logFile, "argv:");
	for (int i = 0; i < argc; ++i)
		std::fprintf(g_logFile, " %ls", argv[i] ? argv[i] : L"(null)");
	std::fprintf(g_logFile, "\n");
	std::fflush(g_logFile);
}

// ---- 提权 ----
static bool is_admin()
{
	BOOL admin = FALSE;
	PSID g = nullptr;
	SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
	if (::AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID,
		DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &g)) {
		::CheckTokenMembership(nullptr, g, &admin);
		::FreeSid(g);
	}
	return admin != FALSE;
}

static std::wstring exe_path()
{
	wchar_t buf[MAX_PATH * 2]{};
	::GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
	return buf;
}

// ---- 完整性级别（IL）----
//
// 为什么需要：原实现只要"不是管理员"就无条件退出，并硬编码打印
// "目标进程为 High 完整性"。这是错的：
//   · 目标可能是 Medium / Low，非管理员完全可以操作；
//   · 这句文案不是实测，会把排查引向"权限不足"的错误方向。
// 改为实测调用方与目标的 IL，只在目标 IL **确实高于**调用方时才拒绝。

static const char* il_name(DWORD il)
{
	switch (il) {
	case 0x0000: return "Untrusted";
	case 0x1000: return "Low";
	case 0x2000: return "Medium";
	case 0x2100: return "MediumPlus";
	case 0x3000: return "High";
	case 0x4000: return "System";
	default:     return "Unknown";
	}
}

// 取进程 IL。失败返回 -1（无法判断，调用方必须区分这与"低权限"）。
static int integrity_of(HANDLE proc)
{
	HANDLE tok{ nullptr };
	if (!::OpenProcessToken(proc, TOKEN_QUERY, &tok))
		return -1;

	BYTE buf[256]{};
	DWORD need{ 0 };
	const auto cls{ static_cast<TOKEN_INFORMATION_CLASS>(25) }; // TokenIntegrityLevel
	if (!::GetTokenInformation(tok, cls, buf, sizeof(buf), &need)) {
		::CloseHandle(tok);
		return -1;
	}
	::CloseHandle(tok);

	auto* label{ reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf) };
	if (!label->Label.Sid)
		return -1;

	const auto cnt{ *::GetSidSubAuthorityCount(label->Label.Sid) };
	const auto sub{ ::GetSidSubAuthority(label->Label.Sid, cnt - 1u) };
	return sub ? static_cast<int>(*sub) : -1;
}


static int relaunch_elevated()
{
	const auto exe{ exe_path() };
	std::wstring args;
	// 保留原参数，追加 --no-elevate 防止递归
	for (int i = 1; i < __argc; ++i) {
		args += L" ";
		args += __wargv[i];
	}
	args += L" --no-elevate";

	logf("需要管理员权限，正在请求提权……原窗口即将关闭。");

	const auto rc{ reinterpret_cast<INT_PTR>(::ShellExecuteW(
		nullptr, L"runas", exe.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL)) };

	if (rc > 32) {
		// 新窗口是本程序自己起的，由它打印后续内容。
		// 这里等一小会让用户能看清这一行，然后退出。
		::Sleep(1500);
		return 0;
	}
	loge("提权失败 (ShellExecuteW=%lld)。请手动右键 -> 以管理员身份运行。", (long long)rc);
	return 6;
}

// ---- 进程/窗口 ----
struct Target {
	DWORD pid{ 0 };
	DWORD tid{ 0 };
	HWND hwnd{ nullptr };
	std::wstring title;
};

static std::vector<DWORD> pids_of(const wchar_t* exe)
{
	std::vector<DWORD> out;
	const auto snap{ ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) };
	if (snap == INVALID_HANDLE_VALUE)
		return out;

	PROCESSENTRY32W pe{};
	pe.dwSize = sizeof(pe);
	if (::Process32FirstW(snap, &pe)) {
		do {
			if (_wcsicmp(pe.szExeFile, exe) == 0)
				out.push_back(pe.th32ProcessID);
		} while (::Process32NextW(snap, &pe));
	}
	::CloseHandle(snap);
	return out;
}

struct WindowSearch {
	DWORD pid{ 0 };
	int bestScore{ -1 };
	HWND bestHwnd{ nullptr };
	DWORD bestTid{ 0 };
	std::wstring bestTitle;
};

static BOOL CALLBACK enum_windows_proc(HWND hwnd, LPARAM lparam)
{
	auto* s{ reinterpret_cast<WindowSearch*>(lparam) };

	DWORD pid{ 0 };
	const auto tid{ ::GetWindowThreadProcessId(hwnd, &pid) };
	if (tid == 0 || pid != s->pid)
		return TRUE;

	const int len{ ::GetWindowTextLengthW(hwnd) };
	if (len <= 0)
		return TRUE;

	std::wstring title(static_cast<size_t>(len) + 1, L'\0');
	const auto written{ ::GetWindowTextW(hwnd, title.data(), len + 1) };
	title.resize(written > 0 ? static_cast<size_t>(written) : 0);

	const bool visible{ ::IsWindowVisible(hwnd) != FALSE };

	// 标题小写后判断是否含 "league of legends"。
	// 不用 CharLowerBuffW：它对 std::wstring::data() 的原地改写在不同
	// MSVC 版本上行为不一致（C++17 前 data() 返回 const）。
	// 手写逐字符转换，行为确定。
	std::wstring lower{ title };
	for (auto& ch : lower) {
		if (ch >= L'A' && ch <= L'Z')
			ch = static_cast<wchar_t>(ch - L'A' + L'a');
	}
	const bool named{ lower.find(L"league of legends") != std::wstring::npos };

	// 硬性门槛：必须是可见窗口，且标题含 league of legends。
	// 只靠打分不够 —— bestScore 从 -1 起，第一个遇到的窗口（哪怕打分 0，
	// 例如 BaseWndA9T4 / Default IME / Temp Window）会被直接选中，
	// 挂到那些内部窗口的线程上，钩子自然不触发。
	if (!visible || !named)
		return TRUE;

	const int score{ 2 };   // 可见 + 命名，固定最高
	if (score > s->bestScore) {
		s->bestScore = score;
		s->bestHwnd = hwnd;
		s->bestTid = tid;
		s->bestTitle = title;
	}
	return TRUE;
}

// 该窗口所在线程是否在泵消息
static bool window_answers(HWND hwnd)
{
	DWORD_PTR result{ 0 };
	const auto ok{ ::SendMessageTimeoutW(
		hwnd, WM_NULL, 0, 0,
		SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &result) };
	return ok != 0;
}

static bool find_target(DWORD pid, Target& out)
{
	WindowSearch s{};
	s.pid = pid;
	::EnumWindows(enum_windows_proc, reinterpret_cast<LPARAM>(&s));

	if (!s.bestHwnd)
		return false;

	if (!window_answers(s.bestHwnd))
		return false;

	out.pid = pid;
	out.tid = s.bestTid;
	out.hwnd = s.bestHwnd;
	out.title = s.bestTitle;
	return true;
}

// ---- DLL 路径解析 ----
static std::wstring read_reg_string(HKEY root, const wchar_t* sub, const wchar_t* value)
{
	HKEY key{};
	if (::RegOpenKeyExW(root, sub, 0, KEY_READ, &key) != ERROR_SUCCESS)
		return {};
	wchar_t buf[1024]{};
	DWORD size{ sizeof(buf) };
	DWORD type{ 0 };
	const auto rc{ ::RegQueryValueExW(key, value, nullptr, &type,
		reinterpret_cast<LPBYTE>(buf), &size) };
	::RegCloseKey(key);
	if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
		return {};
	return buf;
}

static std::wstring self_dir()
{
	auto p{ exe_path() };
	const auto pos{ p.find_last_of(L"\\/") };
	return pos == std::wstring::npos ? L"." : p.substr(0, pos);
}

// 依次尝试：显式指定 -> 注入器同目录 -> 注册表国服路径 -> 当前目录
static std::wstring resolve_dll(const std::wstring& explicitPath)
{
	if (!explicitPath.empty())
		return explicitPath;

	std::vector<std::wstring> candidates;

	candidates.push_back(self_dir() + L"\\" + kDllName);
	candidates.push_back(std::wstring(L".") + L"\\" + kDllName);

	// 注册表：HKCU 优先，其次 HKLM
	for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE }) {
		for (const wchar_t* value : { L"InstallPath", L"InstallLocation" }) {
			auto root_path{ read_reg_string(root, L"SOFTWARE\\Tencent\\LOL", value) };
			if (root_path.empty())
				continue;
			// 末尾是 Game 则上跳一级
			if (root_path.size() >= 5
				&& _wcsicmp(root_path.c_str() + root_path.size() - 4, L"Game") == 0)
				root_path = root_path.substr(0, root_path.size() - 4);
			candidates.push_back(root_path + L"\\Game\\" + kDllName);
			candidates.push_back(root_path + L"\\" + kDllName);
		}
	}

	for (const auto& c : candidates) {
		const auto attr{ ::GetFileAttributesW(c.c_str()) };
		if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))
			return c;
	}
	return {};
}

// ---- 注入 ----
// 关键：hmod 传注入器自己 LoadLibrary 得到的模块句柄。
// 当 dwThreadId 指向另一个进程的线程时，系统会把这个 DLL 映射进目标进程。
static bool hook_thread(HMODULE hmodSelf, DWORD tid, HOOKPROC proc, HHOOK& outHook)
{
	outHook = ::SetWindowsHookExW(WH_GETMESSAGE, proc, hmodSelf, tid);
	if (!outHook) {
		loge("SetWindowsHookExW(WH_GETMESSAGE) 失败, Win32=%lu", ::GetLastError());
		return false;
	}
	return true;
}

// 备选钩子：WH_CALLWNDPROC 在消息被"发送"到窗口过程时触发，
// 不依赖目标线程调用 GetMessage 取消息。
// 若 WH_GETMESSAGE 装了但回调不来，这个是首选替代。
static bool hook_thread_callwndproc(HMODULE hmodSelf, DWORD tid, HOOKPROC proc, HHOOK& outHook)
{
	outHook = ::SetWindowsHookExW(WH_CALLWNDPROC, proc, hmodSelf, tid);
	if (!outHook) {
		loge("SetWindowsHookExW(WH_CALLWNDPROC) 失败, Win32=%lu", ::GetLastError());
		return false;
	}
	return true;
}

// 检查指定模块是否已加载进目标进程。
// 返回三态：1=已加载，0=确定未加载，-1=无法判断（枚举被拒）。
//
// 不能把"枚举失败"当成"未加载"——游戏进程对 EnumProcessModulesEx
// 可能返回 Win32=5(ACCESS_DENIED)，此时我们对模块列表一无所知。
// 把无法判断误报成"从未被映射"会把人引向完全错误的修复方向。
static int module_loaded(DWORD pid, const wchar_t* moduleName)
{
	const auto h{ ::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid) };
	if (!h) {
		loge("OpenProcess 失败 (Win32=%lu)", ::GetLastError());
		return -1;
	}

	int result{ -1 };
	auto mods{ std::make_unique<HMODULE[]>(2048) };
	DWORD needed{ 0 };
	if (::K32EnumProcessModulesEx(h, mods.get(), 2048 * sizeof(HMODULE),
		&needed, LIST_MODULES_ALL)) {
		result = 0;
		const auto count{ needed / sizeof(HMODULE) };
		for (DWORD i = 0; i < count; ++i) {
			wchar_t buf[MAX_PATH]{};
			if (::K32GetModuleBaseNameW(h, mods[i], buf, MAX_PATH)) {
				if (_wcsicmp(buf, moduleName) == 0) {
					result = 1;
					break;
				}
			}
		}
	} else {
		const auto err{ ::GetLastError() };
		loge("EnumProcessModulesEx 失败 (Win32=%lu)", err);
		if (err == 5)
			loge("目标进程拒绝模块枚举 —— 无法判断 DLL 是否已映射");
	}

	::CloseHandle(h);
	return result;
}

static int real_main(int argc, wchar_t** argv)
{
	// 控制台输出是 UTF-8 文本（源码经 /utf-8 编译，字面量即 UTF-8 字节）。
	// 默认代码页是 GBK(936)，不切换就会显示成"鑻遍泟"这类乱码。
	// 输入同样切到 UTF-8，避免 --dll 传入中文路径时读错。
	::SetConsoleOutputCP(CP_UTF8);
	::SetConsoleCP(CP_UTF8);

	log_boot(argc, argv);

	bool probe{ false };
	bool allowElevate{ true };
	std::wstring dllArg;
	DWORD pidArg{ 0 };

	for (int i = 1; i < argc; ++i) {
		const std::wstring a{ argv[i] };
		if (a == L"--probe") probe = true;
		else if (a == L"--no-elevate") allowElevate = false;
		else if (a == L"--dll" && i + 1 < argc) dllArg = argv[++i];
		else if (a == L"--pid" && i + 1 < argc) pidArg = static_cast<DWORD>(_wtoi(argv[++i]));
		else if (a == L"--help" || a == L"-h") {
			std::printf(
				"R3nzSkin 注入器\n"
				"  --probe            只打印目标选择结果，不注入\n"
				"  --dll <path>       指定 R3nzSkin.dll 路径\n"
				"  --pid <n>          指定进程 PID\n"
				"  --no-elevate       不自动请求管理员权限\n");
			return 0;
		}
	}

	logf("R3nzSkin 注入器 v0.2 (build %s %s)", __DATE__, __TIME__);
	const bool admin{ is_admin() };
	logf("管理员权限: %s", admin ? "是" : "否");

	// 记录调用方 IL，供后面与目标 IL 比较。
	// 不确定时用 -1 表示"无法判断"，绝不把它当成"权限不足"。
	const int selfIl{ integrity_of(::GetCurrentProcess()) };
	if (selfIl >= 0)
		logf("调用方完整性级别: %s (0x%X)", il_name(static_cast<DWORD>(selfIl)), selfIl);
	else
		loge("无法判断调用方完整性级别 —— 后续按'未知'处理");

	const auto dllPath{ resolve_dll(dllArg) };
	if (dllPath.empty()) {
		loge("找不到 %ls。请把 DLL 放在注入器同目录，或用 --dll 指定。", kDllName);
		return 4;
	}
	logf("DLL 路径: %ls", dllPath.c_str());

	// 查找目标
	Target target{};
	if (pidArg) {
		logf("使用指定 PID: %lu", pidArg);
		if (!find_target(pidArg, target)) {
			loge("PID %lu 没有可响应的游戏窗口。", pidArg);
			return 5;
		}
	} else {
		logf("正在等待 %ls ...（先启动本程序，再启动游戏）", kGameExe);

		// 只在状态变化时打印一次，避免刷屏
		enum class Stage { NoClient, Lobby, InGame };
		Stage last{ Stage::NoClient };
		bool first{ true };

		for (int round = 0; round < 30 * 60; ++round) {   // 最多等 30 分钟
			const auto pids{ pids_of(kGameExe) };
			const bool hasClient{ !pids_of(L"LeagueClient.exe").empty() };

			const Stage stage{ !pids.empty() ? Stage::InGame
				: (hasClient ? Stage::Lobby : Stage::NoClient) };

			if (first || stage != last) {
				switch (stage) {
				case Stage::NoClient:
					logf("[等待] 未检测到游戏客户端，请启动游戏");
					break;
				case Stage::Lobby:
					logf("[等待] 已检测到客户端 LeagueClient.exe（大厅/选英雄/加载中）");
					break;
				case Stage::InGame:
					logf("[等待] 对局进程已启动，正在选择目标窗口 ...");
					break;
				}
				last = stage;
				first = false;
			}

			if (stage == Stage::InGame) {
				for (auto pid : pids) {
					if (find_target(pid, target))
						goto found;
				}
			}

			::Sleep(1000);
		}
		loge("等待超时（30 分钟），未发现可注入的游戏窗口。");
		return 5;
	}

found:
	logf("发现游戏 pid=%lu tid=%lu", target.pid, target.tid);
	logf("目标窗口: %ls", target.title.c_str());

	// ---- 权限判定：实测 IL，不靠 is_admin() 一刀切 ----
	//
	// 规则：
	//   · 目标 IL 已知且 <= 调用方 IL  -> 直接继续，不提权
	//   · 目标 IL 已知且 >  调用方 IL  -> 需要提权（或告知后退出）
	//   · 任一方 IL 无法判断          -> 不明结论，按"可能不够"处理，但仍先尝试；
	//                                   真正失败会在后面 SetWindowsHookEx/映射处暴露
	{
		int targetIl{ -1 };
		const auto hp{ ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, target.pid) };
		if (!hp) {
			loge("无法打开目标进程查询完整性级别 (Win32=%lu) —— 无法判断", ::GetLastError());
		} else {
			targetIl = integrity_of(hp);
			::CloseHandle(hp);
		}

		if (targetIl >= 0)
			logf("目标完整性级别: %s (0x%X)", il_name(static_cast<DWORD>(targetIl)), targetIl);
		else
			loge("无法判断目标完整性级别");

		const bool known{ selfIl >= 0 && targetIl >= 0 };
		const bool needElevate{ known && targetIl > selfIl };

		if (needElevate) {
			if (allowElevate) {
				logf("目标 IL 高于调用方，需要提权，正在请求……");
				return relaunch_elevated();
			}
			loge("目标 IL(%s) 高于调用方(%s)，且已指定 --no-elevate。",
				il_name(static_cast<DWORD>(targetIl)), il_name(static_cast<DWORD>(selfIl)));
			loge("请右键 -> 以管理员身份运行，或去掉 --no-elevate。");
			return 6;
		}

		if (known) {
			logf("权限检查通过：目标 IL(%s) <= 调用方 IL(%s)，无需提权",
				il_name(static_cast<DWORD>(targetIl)), il_name(static_cast<DWORD>(selfIl)));
		} else {
			loge("IL 无法判断，继续尝试注入（失败会在后续步骤暴露）");
		}
	}

	// 关键自检：tid 必须真的是该窗口的线程，且该线程属于目标进程。
	// 若两者不一致，钩子会挂到别的线程上，永远不会在游戏窗口的消息泵里触发。
	{
		DWORD hwndPid{ 0 };
		const auto hwndTid{ ::GetWindowThreadProcessId(target.hwnd, &hwndPid) };
		logf("自检: 窗口 tid=%lu pid=%lu", hwndTid, hwndPid);
		if (hwndTid != target.tid)
			loge("自检失败：记录的 tid=%lu 与窗口实际 tid=%lu 不一致", target.tid, hwndTid);
		if (hwndPid != target.pid)
			loge("自检失败：窗口属于 pid=%lu，与目标 pid=%lu 不一致", hwndPid, target.pid);

		// 确认线程仍存活
		const auto th{ ::OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, target.tid) };
		if (!th) {
			loge("自检失败：无法打开线程 %lu (Win32=%lu)", target.tid, ::GetLastError());
		} else {
			DWORD code{ 0 };
			if (::GetExitCodeThread(th, &code))
				logf("自检: 线程 %lu 退出码=%lu (259=STILL_ACTIVE)", target.tid, code);
			::CloseHandle(th);
		}
	}

	if (probe) {
		logf("--probe 模式：不实际注入。");
		logf("会注入: pid=%lu tid=%lu dll=%ls", target.pid, target.tid, dllPath.c_str());
		return 0;
	}

	// 加载 DLL 到自身，取得 hmod
	const auto hmodSelf{ ::LoadLibraryW(dllPath.c_str()) };
	if (!hmodSelf) {
		loge("LoadLibraryW 失败, Win32=%lu", ::GetLastError());
		return 7;
	}

	const auto proc{ reinterpret_cast<HOOKPROC>(
		::GetProcAddress(hmodSelf, kHookProcName)) };
	if (!proc) {
		loge("DLL 未导出 %s。请确认 DLL 是本项目构建的版本。", kHookProcName);
		::FreeLibrary(hmodSelf);
		return 7;
	}

	HHOOK hook{ nullptr };
	for (int attempt = 1; attempt <= kMaxHookAttempts; ++attempt) {
		logf("挂钩尝试 %d/%d ...", attempt, kMaxHookAttempts);

		// 关键：挂钩之前先验证目标窗口的消息泵是否可用。
		//
		// 实测证据：同一个游戏窗口，诊断脚本单独测 WM_NULL 是 10/10 全应答，
		// 而注入器在 SetWindowsHookExW 之后测却是 1/5。
		// 两者的唯一差异就是"有没有先装钩子"。
		//
		// 推断：一旦钩子挂上，目标线程在取消息时会被回调进我们的 DLL；
		// 若此时 DLL 尚未完整映射（钩子机制本身要求先映射），
		// 或回调路径阻塞，线程就会卡在消息处理里，表现为后续 SendMessage 超时。
		//
		// 因此顺序必须反过来：先证明消息泵可用，再装钩子。
		// 这样能排除"窗口本身不可用"的干扰，也能避免装钩子反而拖垮线程。
		{
			DWORD_PTR r{ 0 };
			const auto ok{ ::SendMessageTimeoutW(
				target.hwnd, WM_NULL, 0, 0,
				SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &r) };
			if (!ok) {
				const auto err{ ::GetLastError() };
				loge("挂钩前探测失败：目标窗口 2000ms 内未应答 (Win32=%lu)", err);
				loge("此时尚未安装任何钩子，说明该窗口本身不可用。");
				::Sleep(1000);
				if (!find_target(target.pid, target)) {
					loge("目标窗口消失，放弃。");
					break;
				}
				continue;
			}
			logf("挂钩前探测通过：目标窗口正常应答 WM_NULL");
		}

		// 【2026-12-03】事件必须在**装钩之前**创建。
		//
		// 原实现在触发之后才 CreateEventW。虽然 CreateEventW 是幂等的
		// （同名对象会复用），但存在一个真实竞态：DLL 侧 HookProc 若在
		// 注入器创建事件**之前**就 SetEvent，DLL 那张是全新对象，
		// SetEvent 后立即 CloseHandle 就销毁了；注入器随后 CreateEventW
		// 得到的是另一个未置位对象，于是 WaitForSingleObject 必然超时。
		// 先创建 -> DLL 侧 CreateEventW 会打开同一个对象 -> 置位可被观察到。
		const auto evHooked{ ::CreateEventW(nullptr, TRUE, FALSE, kHookedEventName) };
		const auto evReady{ ::CreateEventW(nullptr, TRUE, FALSE, kReadyEventName) };
		if (!evHooked || !evReady) {
			loge("CreateEventW 失败, Win32=%lu", ::GetLastError());
			if (evHooked) ::CloseHandle(evHooked);
			if (evReady) ::CloseHandle(evReady);
			loge("无法建立握手事件，放弃本次挂钩。");
			if (hook) ::UnhookWindowsHookEx(hook);
			::FreeLibrary(hmodSelf);
			return 9;
		}

		if (!hook_thread(hmodSelf, target.tid, proc, hook)) {
			// 线程可能已消失，重新找目标
			::CloseHandle(evHooked);
			::CloseHandle(evReady);
			::Sleep(1000);
			if (!find_target(target.pid, target)) {
				loge("目标窗口消失，放弃。");
				break;
			}
			continue;
		}

		logf("挂钩成功，等待 DLL 进入游戏进程 ...");

		// WH_GETMESSAGE 型钩子只在目标线程"取消息"时被调用。
		// 游戏渲染线程在稳态下可能长时间不产生新消息，回调就不会发生。
		// 主动向该线程投递若干条空消息，逼它走一次消息泵。
		// 这是让钩子生效的必要动作，不是可选优化。
		logf("主动触发目标线程消息泵 ...");
		{
			int posted{ 0 };
			DWORD lastErr{ 0 };
			for (int k = 0; k < 5; ++k) {
				if (::PostThreadMessageW(target.tid, WM_NULL, 0, 0))
					++posted;
				else
					lastErr = ::GetLastError();
				::Sleep(50);
			}
			if (posted == 0) {
				// 1444 = ERROR_INVALID_THREAD_ID
				loge("PostThreadMessage 全部失败 (Win32=%lu)，无法触发消息泵。", lastErr);
				if (lastErr == 1444)
					loge("线程 %lu 已不存在或没有消息队列。", target.tid);
			} else {
				logf("已投递 %d/5 条消息到 tid=%lu", posted, target.tid);
			}
		}

		// 第二条触发路径：把消息投进目标**窗口队列**。
		//
		// 与 SendMessage 的区别（这是关键）：
		//   SendMessage 是直调窗口过程，消息不进队列，WH_GETMESSAGE 没有机会触发；
		//   PostMessage 进队列，目标线程从队列取消息时 WH_GETMESSAGE 才会回调。
		// 所以真正能触发钩子的是 PostMessage，而不是 SendMessage。
		//
		// 【2026-12-03 修改】原实现在这里连续 5 次调用
		//   SendMessageTimeoutW(500ms, SMTO_ABORTIFHUNG|SMTO_BLOCK)
		// 累计阻塞目标线程 2.5 秒，且发生在 DLL 刚映射、DllAttach 正在初始化的时刻。
		// 这本身就可能是"装钩后 WM_NULL 超时 / Hooked 事件不来"的来源
		// —— 即注入器在观测自己制造的阻塞。改为：
		//   1) 只用非阻塞的 PostMessage 触发（进队列）
		//   2) 之后做**单次** 2000ms 探测，且不再带 SMTO_BLOCK
		{
			int posted{ 0 };
			DWORD lastErr{ 0 };
			for (int k = 0; k < 5; ++k) {
				if (::PostMessageW(target.hwnd, WM_NULL, 0, 0))
					++posted;
				else
					lastErr = ::GetLastError();
				::Sleep(50);
			}
			if (posted)
				logf("已向目标窗口队列投递 %d/5 条 WM_NULL", posted);
			else
				loge("PostMessage 全部失败 (Win32=%lu)，无法触发窗口消息泵", lastErr);
		}

		// 单次、非阻塞式探测：只验证"目标线程是否还在处理消息"，
		// 不再连续轰炸，也不再持有 SMTO_BLOCK。
		{
			DWORD_PTR r{ 0 };
			const auto ok{ ::SendMessageTimeoutW(
				target.hwnd, WM_NULL, 0, 0,
				SMTO_ABORTIFHUNG, 2000, &r) };
			if (ok) {
				logf("探测通过：目标窗口 2000ms 内应答 WM_NULL");
			} else {
				const auto err{ ::GetLastError() };
				loge("探测失败：目标窗口 2000ms 内未应答 (Win32=%lu)", err);
				if (err == 1400)
					loge("窗口句柄失效，窗口可能已销毁");
				else if (err == 1460)
					loge("目标线程未在 2000ms 内处理消息");
			}
		}

		// 两级等待，用于区分失败原因：
		//   Hooked_v2 —— HookProc 首次被调用，说明 DLL 确实已映射进游戏
		//   Ready_v1  —— 初始化全部完成
		// SetWindowsHookEx 返回非空只说明钩子注册成功，不代表 DLL 已注入。
		//
		// 注意：evHooked / evReady 已在**装钩之前**创建（见上方说明），
		// 此处不再重复创建，否则会把已置位的事件替换成新的未置位对象。

		const auto waitHooked{ ::WaitForSingleObject(evHooked, 20000) };
		if (waitHooked != WAIT_OBJECT_0) {
			// 在降级之前先做一件更根本的检查：DLL 到底有没有被映射进游戏进程。
			// HookProc 事件不来，有两种完全不同的原因：
			//   a) DLL 根本没进进程 -> 钩子链路问题
			//   b) DLL 进了但 HookProc 没被调用 -> 钩子触发问题
			// 枚举模块能直接区分这两者，比看事件可靠。
			logf("检查目标进程模块列表，确认 DLL 是否已映射 ...");
			switch (module_loaded(target.pid, kDllName)) {
			case 1:
				loge("发现 R3nzSkin.dll 已在游戏进程中 —— DLL 已映射，");
				loge("但 HookProc 未被调用。这说明是钩子触发问题，不是注入问题。");
				break;
			case 0:
				logf("目标进程中未发现 R3nzSkin.dll —— DLL 从未被映射。");
				break;
			default:
				loge("无法判断 DLL 是否已映射（模块枚举被拒）。");
				loge("这不等于'未映射'，不要据此认定注入失败。");
				break;
			}

			// WH_GETMESSAGE 未触发。先别放弃：换成 WH_CALLWNDPROC 再试一次。
			// 后者在"消息发送到窗口过程"时触发，不依赖 GetMessage。
			loge("WH_GETMESSAGE 20 秒内未触发，改用 WH_CALLWNDPROC 重试 ...");
			::UnhookWindowsHookEx(hook);

			HHOOK hook2{ nullptr };
			if (hook_thread_callwndproc(hmodSelf, target.tid, proc, hook2)) {
				logf("WH_CALLWNDPROC 挂钩成功，再次触发窗口消息 ...");

				// 同主路径：只用非阻塞 PostMessage 触发，不再连续 SMTO_BLOCK 轰炸。
				// WH_CALLWNDPROC 在消息被送到窗口过程时触发，
				// PostMessage 进队列后由目标线程取出并 Dispatch 即可命中。
				{
					int posted{ 0 };
					for (int k = 0; k < 5; ++k) {
						if (::PostMessageW(target.hwnd, WM_NULL, 0, 0))
							++posted;
						::Sleep(50);
					}
					logf("已向目标窗口队列投递 %d/5 条 WM_NULL (CALLWNDPROC 路径)", posted);
				}

				const auto wait2{ ::WaitForSingleObject(evHooked, 20000) };
				if (wait2 == WAIT_OBJECT_0) {
					logf("WH_CALLWNDPROC 生效，DLL 已进入游戏进程。");
					hook = hook2;   // 用这个钩子继续
					goto hooked_ok;
				}
				loge("WH_CALLWNDPROC 20 秒内仍未触发。");
				::UnhookWindowsHookEx(hook2);
			}

			::CloseHandle(evHooked);
			::CloseHandle(evReady);

			loge("两种钩子均未触发，DLL 无法被映射进游戏进程。");
			loge("已排除：进程存在、窗口选中、钩子注册成功、消息已投递。");
			loge("待查：游戏窗口线程是否真的运行标准消息泵。");
			logf("详细记录见 %%TEMP%%\\r3nz_inj.log");
			return 8;
		}

	hooked_ok:
		logf("DLL 已进入游戏进程（收到 Hooked 事件），等待初始化完成 ...");

		const auto waitReady{ ::WaitForSingleObject(evReady, 30000) };
		::CloseHandle(evHooked);
		::CloseHandle(evReady);

		if (waitReady == WAIT_OBJECT_0) {
			logf("DLL 初始化完成（收到 Ready 事件）。");
			logf("注入成功。日志见 %%TEMP%%\\r3nz_sig.log");
			logf("按 Ctrl+C 退出（DLL 会随游戏进程退出而卸载）。");
			// 跟随进程存活
			while (true) {
				const auto h{ ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
					FALSE, target.pid) };
				if (!h) break;
				DWORD code{ 0 };
				::GetExitCodeProcess(h, &code);
				::CloseHandle(h);
				if (code != STILL_ACTIVE) break;
				::Sleep(1000);
			}
			logf("游戏已退出。");
			::UnhookWindowsHookEx(hook);
			return 0;
		}

		loge("DLL 已进入进程，但 30 秒内初始化未完成。");
		loge("说明：钩子生效、DLL 被调用，但 DllAttach 里的扫描/挂钩没跑完。");
		loge("请检查 %%TEMP%%\\r3nz_sig.log 是否存在：");
		loge("  · 存在  -> 看里面的 hits 与 resolved，多半是特征码没命中");
		loge("  · 不存在-> DllAttach 卡在等待 game_state，或更早就退出了");
		::UnhookWindowsHookEx(hook);
		return 8;
	}

	::FreeLibrary(hmodSelf);
	return 9;
}
// ---- 统一出口 ----
// 双击运行时，进程退出会连控制台一起关掉，导致错误信息一闪而过。
// 这里包一层：正常交互（有父控制台、从命令行调用）时不停顿；
// 从资源管理器双击启动时（控制台是新建的、且以非 0 退出号结束）等待按键。
static bool launched_from_explorer()
{
	// 双击启动时没有父控制台，GetConsoleProcessList 只返回自己
	DWORD pids[8]{};
	const auto n{ ::GetConsoleProcessList(pids, 8) };
	return n <= 1;
}

int wmain(int argc, wchar_t** argv)
{
	const auto rc{ real_main(argc, argv) };

	ensure_log();
	if (g_logFile) {
		std::fprintf(g_logFile, "===== 退出码 %d =====\n", rc);
		std::fflush(g_logFile);
		std::fclose(g_logFile);
		g_logFile = nullptr;
	}

	if (launched_from_explorer()) {
		// 关键：先 flush 所有输出，再等按键。
		// 否则控制台缓冲区里的内容可能还没刷出来，用户以为程序"没输出"。
		std::printf("\n按任意键关闭窗口……\n");
		std::fflush(stdout);
		::FlushFileBuffers(::GetStdHandle(STD_OUTPUT_HANDLE));

		// 不用 FlushConsoleInputBuffer：部分终端下它会把按键吃掉。
		(void)_getch();
	}
	return rc;
}
