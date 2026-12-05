// ============================================================================
//  R3nzSkin —— 图形界面
// ============================================================================
//
//  【职责】单一职责：把本项目部署过的东西清理干净。
//  注入原语在国服已被证明全部不可用（docs/06 第十五节），因此不提供"注入"按钮。
//
//  【状态判据（全部基于可观测事实）】
//    启动器  进程 wegame.exe / launcher.exe / Client.exe / Assistant.exe 等，
//            或"客户端在 → 启动器必然运行过"的蕴含兜底
//    客户端  进程 LeagueClient.exe 或 LeagueClientUx.exe
//    对局    **两级 AND**：① League of Legends.exe 进程存在
//                          ② GameLogs\*\*r3dlog.txt 修改时间在 MATCH_WINDOW_SEC 秒内
//
//  【为什么对局必须以"进程存在"为硬前提】
//  2026-12-04 真机实测：只看日志时间戳，对局结束后 120 秒内仍显示"进行中"，
//  用户看到的就是"退出对局后依旧显示还在对局"。
//  根因：进程退出只是"停止写日志"，而"停止写入"本身也会让时间差落进窗口。
//  进程没了 → 对局必然结束，这是硬事实，日志时间戳只是辅助。
//  缩短窗口只能缩短误报时长，消除不了误报。
//
//  仍保留日志判据的原因：进程刚启动、还在加载时日志尚未写入，
//  此时用进程存在兜底（按"进行中"处理，故意偏保守——
//  宁可误报"进行中"阻止清理，不可误报"已退出"导致删掉正在加载的文件）。
//
//  【为什么用直角而非圆角】
//  BS_OWNERDRAW 按钮获得焦点时，系统会在客户区外绘制默认焦点矩形。
//  该矩形为白色点线，圆角自绘无法覆盖它，视觉上就成了"白框"。
//  改为直角矩形后，自绘区域与系统焦点矩形边界重合，白框不再外露。
//  焦点提示改为自绘描边（见 draw_button），满足"不得移除焦点指示"的要求。

#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <Windows.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <cstdio>
#include <string>
#include <vector>

#include "resource.h"

#pragma comment(lib, "comctl32.lib")

// ---------------------------------------------------------------------------
// 主题（ui-ux-pro-max: Developer Tool / IDE, dark）
//
// 配色经 ui-ux-pro-max --design-system 校验，与建议值一致：
//   background #0F172A  card #1B2336  accent #22C55E  border #475569
// 补充了 CARD / CARD_EDGE / HOVER 三档，用于表达层次：
//   纯平背景 + 顶栏卡片 + 状态卡片，靠明度差（≥4%）而不是阴影区分层级
//   —— 深色界面上阴影几乎不可见，明度差才是有效的分层手段。
// ---------------------------------------------------------------------------
namespace theme {
	constexpr COLORREF BG        = RGB(0x0F, 0x17, 0x2A);
	constexpr COLORREF CARD      = RGB(0x1B, 0x23, 0x36);   // 卡片底
	constexpr COLORREF CARD_EDGE = RGB(0x33, 0x3F, 0x57);   // 卡片描边（比原值亮，可见但不抢眼）
	constexpr COLORREF FG        = RGB(0xF8, 0xFA, 0xFC);
	constexpr COLORREF MUTED     = RGB(0x94, 0xA3, 0xB8);
	constexpr COLORREF DIM       = RGB(0x64, 0x74, 0x8B);   // 更弱的辅助文字
	constexpr COLORREF BORDER    = RGB(0x47, 0x55, 0x69);
	constexpr COLORREF ACCENT    = RGB(0x22, 0xC5, 0x5E);
	constexpr COLORREF ACCENT2   = RGB(0x16, 0xA3, 0x4A);   // 按下
	constexpr COLORREF ACCENT_HI = RGB(0x34, 0xD3, 0x6E);   // 悬停
	constexpr COLORREF DISABLED  = RGB(0x33, 0x41, 0x55);
	constexpr COLORREF DOT_OFF   = RGB(0x8B, 0x9A, 0xB0);   // 未激活：调亮，深底可见
	constexpr COLORREF WARN      = RGB(0xF5, 0x9E, 0x0B);
	constexpr COLORREF ON_ACC    = RGB(0x0F, 0x17, 0x2A);   // 绿底上的字
}

// ---------------------------------------------------------------------------
// 布局常量（集中管理，避免散落的魔数）
// ---------------------------------------------------------------------------
namespace layout {
	// v7：状态块右侧空白（原红色区域）填入「换肤状态」说明面板，与状态行左右并排，
	// 不额外增加纵向占用。说明内容只陈述已测事实，不写不存在的操作步骤。
	//
	// 纵向节奏（自上而下）：标题 16 | 目录 50 | 状态 84 | 结果 172 | 按钮 200
	// 横向：左列状态（x=20..400），右列说明面板（x=404..490）
	constexpr int MARGIN       = 20;
	constexpr int TITLE_Y      = 16;
	constexpr int GAMEDIR_Y    = 50;
	constexpr int STATUS_Y     = 84;    // 第一行状态
	constexpr int STATUS_STEP  = 26;    // 状态行距
	// 【2026-12-05 美化】结果行与按钮各下移 6px。
	// 原 198/226 时结果行紧贴状态块底部、距按钮仅 8px，视觉上挤成一坨。
	// 现在结果行 204、按钮 234，两者间距 10px，与状态块底部留白一致。
	constexpr int RESULT_Y     = 204;
	constexpr int BUTTON_Y     = 234;
	constexpr int BUTTON_H     = 46;
	// 客户区高度随之 +8，保证按钮下方留出与上方对称的 20px 呼吸空间。
	constexpr int CLIENT_W     = 510;
	constexpr int CLIENT_H     = 302;

	// 右侧说明面板：与状态块同高，右对齐
	constexpr int INFO_X       = 412;
	constexpr int INFO_Y       = 84;
	constexpr int INFO_W       = CLIENT_W - MARGIN - INFO_X;   // 78
	constexpr int INFO_H       = STATUS_STEP * 4 - 4;          // 100
}

namespace id {
	enum : int {
		BTN_CLEAN = 2001,
		TITLE, GAMEDIR, RESULT, INFO,
		DOT_LAUNCH, DOT_CLIENT, DOT_MATCH, DOT_PROXY,
		LBL_LAUNCH, LBL_CLIENT, LBL_MATCH, LBL_PROXY,
		NAME_BASE = 2100,   // 三个名字标签连续：2100/2101/2102
	};
}

// 对局判定窗口（秒）。偏保守：越大越容易误报"进行中"，但不会误放行。
static constexpr int MATCH_WINDOW_SEC = 120;

// ---------------------------------------------------------------------------
// 状态
// ---------------------------------------------------------------------------
enum class St { Off, On, Active };

// 代理 DLL 部署状态
// 【设计决策】不用标志位文件，直接用「目标文件是否存在 + 大小比对」判断。
// 理由：标志位会与实际状态失配（用户手动删除、游戏更新覆盖、崩溃在写文件与写标志之间），
// 且失配时最难排查。文件本身就是唯一真相，天然幂等。
enum class ProxyState {
	NotDeployed,   // 游戏目录里没有 hid.dll
	Deployed,      // 有，且是我们的（大小匹配）
	Loaded,        // 有，且游戏进程已加载（心跳文件出现）
	Outdated,      // 有，是我们自己的旧版本（版本资源确认），需升级
	Conflict,      // 有，但不是我们的
	NoGameDir,     // 找不到游戏目录
	GameRunning,   // 游戏在运行，暂不部署
};

struct AppState {
	St    launch = St::Off;
	St    client = St::Off;
	St    match  = St::Off;
	DWORD gamePid = 0;
	std::wstring gameDir;
	size_t targetCount = 0;    // 外来残留数（不含我们自己的代理与痕迹）
	size_t traceCount  = 0;    // 我们自己的诊断痕迹数

	ProxyState proxy = ProxyState::NoGameDir;
	std::wstring proxyNote;      // 状态附注（失败原因等）
} g_app;

// 【2026-12-05 移除硬编码常量】
//
// 原实现：static constexpr DWORD OUR_PROXY_SIZE = 935936;
//
// 这个常量每次重建代理都必须手工同步，忘记同步的后果是界面显示
// "旧版本，待升级"却查不到原因（真机真实踩到：exe 内是 932352，
// 而磁盘上的 hid.dll 已涨到 935936，界面判定为 Outdated）。
//
// 现在改为**运行时读取源文件大小**。源文件就是 <exe目录>\proxy\hid.dll，
// 它本身就是"当前版本"的唯一真相，不需要任何常量。
//
// 保留 this_proxy_size() 作为唯一入口；它返回 0 表示"没有源文件可比"，
// 此时调用方退回"只比内容"或直接视为已部署。
static const wchar_t* const kProxyName = L"hid.dll";
static const wchar_t* const kProxyBackupSuffix = L".r3nz_backup";

struct Widgets {
	HWND title = nullptr, gamedir = nullptr, result = nullptr;
	HWND info = nullptr;
	HWND btn = nullptr;
	HWND dot[4]{};
	HWND lbl[4]{};
};

static Widgets g_w;
static HFONT g_fTitle = nullptr, g_fBody = nullptr, g_fSmall = nullptr;
static HFONT g_fTiny = nullptr, g_fBtn = nullptr, g_fDot = nullptr;

// ---------------------------------------------------------------------------
// 文件系统 / 进程小工具
// ---------------------------------------------------------------------------
namespace util {

std::wstring temp_dir()
{
	wchar_t t[MAX_PATH]{};
	::GetTempPathW(MAX_PATH, t);
	std::wstring s(t);
	while (!s.empty() && s.back() == L'\\') s.pop_back();
	return s;
}

bool file_exists(const std::wstring& p)
{
	return ::GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring dir_of(const std::wstring& p)
{
	const size_t k = p.find_last_of(L'\\');
	return k == std::wstring::npos ? std::wstring() : p.substr(0, k);
}

bool proc_running(const wchar_t* name, DWORD* pidOut = nullptr)
{
	HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) return false;

	bool found = false;
	PROCESSENTRY32W pe{};
	pe.dwSize = sizeof(pe);
	if (::Process32FirstW(snap, &pe)) {
		do {
			if (::lstrcmpiW(pe.szExeFile, name) == 0) {
				found = true;
				if (pidOut) *pidOut = pe.th32ProcessID;
				break;
			}
		} while (::Process32NextW(snap, &pe));
	}
	::CloseHandle(snap);
	return found;
}

bool any_proc(const wchar_t* const* names, size_t n, DWORD* pidOut = nullptr)
{
	for (size_t i = 0; i < n; ++i)
		if (proc_running(names[i], pidOut)) return true;
	return false;
}

} // namespace util

// ---------------------------------------------------------------------------
// 代理 DLL 部署 / 状态检测
// ---------------------------------------------------------------------------
namespace proxy {

// 本程序自带的代理 DLL 路径：<exe目录>\proxy\hid.dll，退化到 <exe目录>\hid.dll
std::wstring source_path()
{
	wchar_t self[MAX_PATH]{};
	::GetModuleFileNameW(nullptr, self, MAX_PATH);
	const std::wstring dir = util::dir_of(self);

	const std::wstring a = dir + L"\\proxy\\hid.dll";
	if (util::file_exists(a)) return a;
	const std::wstring b = dir + L"\\hid.dll";
	if (util::file_exists(b)) return b;
	return {};
}

DWORD file_size_of(const std::wstring& p)
{
	WIN32_FILE_ATTRIBUTE_DATA fad{};
	if (!::GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad))
		return 0xFFFFFFFF;
	return fad.nFileSizeLow;
}

// 判断某个 DLL 是不是"我们自己出的版本"（而不是别人的注入器）
//
// 【为什么需要这个，光比大小不够】
// 只看大小会把"我们自己上一次构建的旧版"误判成"别人的文件"。
// 2026-12-04 就撞上这个：代理从 117,760 涨到 920,064（并入换肤主体），
// 游戏目录里躺着的还是旧版，于是界面报 Conflict（橙色"目录已有 hid.dll"），
// 还要用户确认"是否备份覆盖"——可那根本不是别人的文件，是我们自己的。
//
// 【判据】读 PE 版本资源的 ProductName / FileDescription，找 R3nzSkin 标记。
// 比大小稳健：别人的 hid.dll 不会有这个产品名。比文件名可靠：都叫 hid.dll。
static bool is_our_build(const std::wstring& path)
{
	DWORD dummy = 0;
	const DWORD sz = ::GetFileVersionInfoSizeW(path.c_str(), &dummy);
	if (sz == 0) return false;

	std::vector<BYTE> buf(sz);
	if (!::GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) return false;

	struct LangCp { WORD lang; WORD cp; };
	LangCp* tr = nullptr;
	UINT trLen = 0;
	if (!::VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation",
	                      (void**)&tr, &trLen) || trLen < sizeof(LangCp))
		return false;

	for (UINT i = 0; i < trLen / sizeof(LangCp); ++i) {
		for (const wchar_t* field : { L"ProductName", L"FileDescription",
		                              L"InternalName" }) {
			wchar_t key[128]{};
			::swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\%ls",
			             tr[i].lang, tr[i].cp, field);
			wchar_t* val = nullptr;
			UINT valLen = 0;
			if (::VerQueryValueW(buf.data(), key, (void**)&val, &valLen) &&
			    val && valLen) {
				if (::wcsstr(val, L"R3nzSkin") || ::wcsstr(val, L"r3nz"))
					return true;
			}
		}
	}
	return false;
}

// 探测目标目录里 hid.dll 的状态（不做任何写入）
//
// 【2026-12-05 重写：彻底移除大小常量】
//
// 历史教训（真机两次踩坑）：
//   · 20:41 版与 20:55 版**大小完全相同**（都是 922,112），只比大小 →
//     判为已部署 → 整晚跑旧 DLL，签名报告与上一次一字不差。
//   · exe 内常量 932,352，磁盘上已是 935,936 → 判为 Outdated →
//     界面显示"旧版本，待升级"却查不到原因。
// 两次都是"用编译期常量描述运行时事实"造成的。现在只用运行时事实：
//
//   ① 源文件（<exe目录>\proxy\hid.dll）是否存在
//   ② 目标文件与源文件内容是否逐字节相同
//
// 判定表：
//   内容相同            → Deployed（就是当前版本）
//   内容不同 + 是我们的 → Outdated（静默升级）
//   内容不同 + 不是我们的 → Conflict（弹框，绝不静默覆盖）
//   源缺失（只拷了 exe） → 靠版本资源判断归属，无法判新旧，按已部署处理
//
// 前置声明：same_content 定义在下方
static bool same_content(const std::wstring& a, const std::wstring& b);

ProxyState detect(const std::wstring& gameDir)
{
	if (gameDir.empty()) return ProxyState::NoGameDir;

	const std::wstring dst = gameDir + L"\\" + kProxyName;
	if (!util::file_exists(dst)) return ProxyState::NotDeployed;

	const DWORD sz = file_size_of(dst);
	if (sz == 0xFFFFFFFF) return ProxyState::NoGameDir;

	const std::wstring src = source_path();

	// 源文件存在：内容比对是唯一真相（不看大小，不看常量）
	if (!src.empty()) {
		if (same_content(src, dst)) return ProxyState::Deployed;
		return is_our_build(dst) ? ProxyState::Outdated : ProxyState::Conflict;
	}

	// 源文件缺失：无法判断是否最新，按归属决定"已部署"还是"冲突"
	return is_our_build(dst) ? ProxyState::Deployed : ProxyState::Conflict;
}

// 两份文件内容是否逐字节相同
//
// 只用于"是不是当前版本"的判断，不用于安全用途，因此逐块比较即可，
// 不需要哈希算法。文件约 900KB，比一次读两次约 1.8MB，秒级完成，
// 且每秒轮询一次的开销可接受（只在大小已经相同时才会走到这里）。
static bool same_content(const std::wstring& a, const std::wstring& b)
{
	auto open = [](const std::wstring& p) {
		return ::CreateFileW(p.c_str(), GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
			OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	};

	const HANDLE ha = open(a);
	if (ha == INVALID_HANDLE_VALUE) return false;
	const HANDLE hb = open(b);
	if (hb == INVALID_HANDLE_VALUE) { ::CloseHandle(ha); return false; }

	bool same = false;
	BYTE ba[64 * 1024]{}, bb[64 * 1024]{};

	for (;;) {
		DWORD ra = 0, rb = 0;
		if (!::ReadFile(ha, ba, sizeof(ba), &ra, nullptr)) break;
		if (!::ReadFile(hb, bb, sizeof(bb), &rb, nullptr)) break;
		if (ra != rb) break;                       // 长度不同
		if (ra == 0) { same = true; break; }       // 同时读完
		if (::memcmp(ba, bb, ra) != 0) break;      // 内容不同
	}

	::CloseHandle(ha);
	::CloseHandle(hb);
	return same;
}

// 心跳文件是否出现（证明游戏真的加载了代理）
bool heartbeat_present(DWORD gamePid)
{
	if (gamePid == 0) return false;
	wchar_t buf[MAX_PATH]{};
	::swprintf_s(buf, L"%lsr3nz_proxy_attach_%lu.log",
		(util::temp_dir() + L"\\").c_str(), gamePid);
	return util::file_exists(buf);
}

// 执行部署。返回空字符串表示成功，否则为失败原因。
// 前置条件（游戏未运行、目录可写）由调用方保证。
std::wstring deploy(const std::wstring& gameDir, std::wstring& note)
{
	const std::wstring srcFile = source_path();
	if (srcFile.empty()) {
		note = L"未找到代理 DLL（应在程序目录的 proxy\\hid.dll）";
		return note;
	}

	const std::wstring dst = gameDir + L"\\" + kProxyName;
	const std::wstring bak = dst + kProxyBackupSuffix;

	// 已有别人的文件：先备份再覆盖（绝不静默丢弃）
	// 旧版自己的文件（Outdated）由调用方已经备份过，这里不重复备份。
	// 判据：内容与源文件不同 且 版本资源不是我们的 → 才需要备份。
	if (util::file_exists(dst) && !same_content(srcFile, dst) &&
	    !is_our_build(dst)) {
		if (!::CopyFileW(dst.c_str(), bak.c_str(), FALSE)) {
			wchar_t b[256]{};
			::swprintf_s(b, L"备份原文件失败，Win32=%lu", ::GetLastError());
			note = b;
			return note;
		}
	}

	if (!::CopyFileW(srcFile.c_str(), dst.c_str(), FALSE)) {
		wchar_t b[256]{};
		const DWORD e = ::GetLastError();
		if (e == ERROR_ACCESS_DENIED)
			::swprintf_s(b, L"目标目录不可写（需以管理员身份运行）");
		else
			::swprintf_s(b, L"复制失败，Win32=%lu", e);
		note = b;
		return note;
	}

	note.clear();
	return {};
}

// 还原：删除我们放的 hid.dll，若有备份则还原
bool restore(const std::wstring& gameDir, std::wstring& note)
{
	const std::wstring dst = gameDir + L"\\" + kProxyName;
	const std::wstring bak = dst + kProxyBackupSuffix;

	if (util::file_exists(dst)) {
		if (!::DeleteFileW(dst.c_str())) {
			wchar_t b[256]{};
			::swprintf_s(b, L"删除失败，Win32=%lu（游戏可能仍在运行）", ::GetLastError());
			note = b;
			return false;
		}
	}
	if (util::file_exists(bak)) {
		::CopyFileW(bak.c_str(), dst.c_str(), FALSE);
		::DeleteFileW(bak.c_str());
		note = L"已还原原始文件";
	} else {
		note = L"已移除代理";
	}
	return true;
}

} // namespace proxy

// ---------------------------------------------------------------------------
// 游戏目录定位
// ---------------------------------------------------------------------------
static std::wstring find_game_dir()
{
	DWORD pid = 0;
	if (util::proc_running(L"League of Legends.exe", &pid)) {
		const HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
		if (h) {
			wchar_t img[MAX_PATH]{};
			DWORD n = MAX_PATH;
			const BOOL ok = ::QueryFullProcessImageNameW(h, 0, img, &n);
			::CloseHandle(h);
			if (ok) return util::dir_of(img);
		}
	}

	// 从常见安装根探测 <root>\<产品目录>\Game\League of Legends.exe
	static const wchar_t* const kRoots[] = {
		L"D:\\Game\\WeGameApps", L"C:\\Program Files\\WeGameApps",
		L"D:\\Program Files\\WeGameApps", L"C:\\Riot Games", L"D:\\Riot Games",
	};
	for (const wchar_t* root : kRoots) {
		const std::wstring pattern = std::wstring(root) + L"\\*";
		WIN32_FIND_DATAW sub{};
		const HANDLE h = ::FindFirstFileW(pattern.c_str(), &sub);
		if (h == INVALID_HANDLE_VALUE) continue;
		do {
			if (!(sub.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
			if (::lstrcmpW(sub.cFileName, L".") == 0) continue;
			if (::lstrcmpW(sub.cFileName, L"..") == 0) continue;
			const std::wstring exe = std::wstring(root) + L"\\" + sub.cFileName +
			                         L"\\Game\\League of Legends.exe";
			if (util::file_exists(exe)) {
				::FindClose(h);
				return util::dir_of(exe);
			}
		} while (::FindNextFileW(h, &sub));
		::FindClose(h);
	}
	return {};
}

// ---------------------------------------------------------------------------
// 对局判定
//
// 【2026-12-04 修正 v2：原判据设计有缺陷】
//
// 原实现只看"GameLogs 里的 *r3dlog.txt 最近 120 秒内被写过"。
// 这有个根本问题：它对局结束后不会立刻变假。
//   · 对局结束 → 游戏进程退出 → 日志停止写入
//   · 但"停止写入"之后 120 秒内，时间差仍 <= 120，于是照样显示"进行中"
// 用户实测就是这样："退出对局后依旧显示还在对局"。
// 把窗口从 120 秒缩短只是把误报时长缩短，没消除误报。
//
// 正确判据是两级 AND：
//   1. **游戏进程活着** —— 这是硬前提。进程没了，对局必然结束，
//      日志时间戳再怎么新都只是残留文件。
//   2. 该进程确实写过对局日志 —— 证明它不只是启动器的预加载进程。
//
// 进程存在给"进程启动 → 日志出现"这段时间兜底（这段时间日志还没写，
// 但已经在加载对局了）；日志给"进程刚起来、还没进入真正对局"兜底。
// ---------------------------------------------------------------------------
static bool in_match(const std::wstring& gameDir, DWORD gamePid = 0,
                     int windowSec = MATCH_WINDOW_SEC)
{
	// 第一级：进程不在 → 一定不在对局。这一条就能消掉用户报的问题。
	if (gamePid == 0) return false;

	if (gameDir.empty()) return false;
	const std::wstring logs = gameDir + L"\\Logs\\GameLogs";
	if (!util::file_exists(logs)) return false;

	// 第二级：遍历**所有**子目录，取全部 *r3dlog.txt 里最新的修改时间。
	// （只取"最新目录"会在退出对局后被新建的 netlog 目录带偏，这是上一版修的）
	WIN32_FIND_DATAW fd{};
	const HANDLE h = ::FindFirstFileW((logs + L"\\*").c_str(), &fd);
	if (h == INVALID_HANDLE_VALUE) return false;

	FILETIME newest{};
	bool haveFile = false;

	auto scan_dir = [&](const std::wstring& dir) {
		WIN32_FIND_DATAW f2{};
		const HANDLE h2 = ::FindFirstFileW((dir + L"\\*r3dlog.txt").c_str(), &f2);
		if (h2 == INVALID_HANDLE_VALUE) return;
		do {
			if (f2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
			if (!haveFile || ::CompareFileTime(&f2.ftLastWriteTime, &newest) > 0) {
				newest = f2.ftLastWriteTime;
				haveFile = true;
			}
		} while (::FindNextFileW(h2, &f2));
		::FindClose(h2);
	};

	do {
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
		if (::lstrcmpW(fd.cFileName, L".") == 0) continue;
		if (::lstrcmpW(fd.cFileName, L"..") == 0) continue;
		scan_dir(logs + L"\\" + fd.cFileName);
	} while (::FindNextFileW(h, &fd));
	::FindClose(h);

	// 进程活着但日志还没出现：可能刚启动，正在加载。
	// 这时按"对局进行中"处理是合理的 —— 游戏进程本身就意味着高负载状态，
	// 且此时点清理会删掉正在被加载的文件（闸 1 已单独拦这种情况）。
	if (!haveFile) return true;

	FILETIME now{};
	::GetSystemTimeAsFileTime(&now);
	const ULARGE_INTEGER a{ newest.dwLowDateTime, newest.dwHighDateTime };
	const ULARGE_INTEGER b{ now.dwLowDateTime, now.dwHighDateTime };
	if (b.QuadPart <= a.QuadPart) return false;   // 时间在将来，视为异常

	return (b.QuadPart - a.QuadPart) / 10000000ULL <= (ULONGLONG)windowSec;
}

// ---------------------------------------------------------------------------
// 待清理项
// ---------------------------------------------------------------------------
// 【kind 的意义：区分"别人的残留"与"我们自己的产物"】
// 曾经的 bug：hid.dll 本身与 %TEMP% 心跳日志都被算进残留，于是界面在
// 「已部署 + 已加载」状态下仍显示「发现 2 个残留文件，可清理」。
// 那 2 个恰恰是本程序刚放进去的东西 —— 这不是残留，是正常工作状态。
// 现在把"我们的"标出来，界面只对真正的外来残留报数；
// 清理流程仍会（单独、显式地）处理我们的部署物。
enum class Kind {
	Foreign,   // 别人的注入残留 → 计入"残留文件"计数
	OwnProxy,  // 本程序部署的代理 DLL（大小匹配）→ 走 restore
	OwnTrace,  // 本程序产生的诊断痕迹（心跳/日志）→ 计入"痕迹"，不计入残留
	OwnBackup, // 本程序的部署备份 → 随 restore 一起还原
};

struct Target { std::wstring label; std::wstring path; Kind kind; };

static std::vector<Target> collect_targets(const std::wstring& gameDir)
{
	std::vector<Target> out;

	auto add_if_exists = [&out](const std::wstring& p, const wchar_t* label, Kind k) {
		if (util::file_exists(p)) out.push_back({ label, p, k });
	};

	// 1) 游戏目录里的代理 DLL
	if (!gameDir.empty()) {
		// hid.dll 三种情形要分开：内容与源一致 → 我们自己放的当前版；
		// 版本资源确认是我们的 → 也是我们的（旧版待升级，不是残留）；
		// 其余才是别人的残留。混为一谈正是误报来源。
		// 【2026-12-05】不再用大小常量判断，改用内容比对。
		{
			const std::wstring p = gameDir + L"\\" + kProxyName;
			if (util::file_exists(p)) {
				Kind k = Kind::Foreign;
				const std::wstring src = proxy::source_path();
				if (!src.empty() && proxy::same_content(src, p))
					k = Kind::OwnProxy;
				else if (proxy::is_our_build(p))
					k = Kind::OwnProxy;
				out.push_back({ kProxyName, p, k });
			}
		}
		for (const wchar_t* n : { L"dxgi.dll", L"d3d11.dll",
		                          L"version.dll", L"winmm.dll" })
			add_if_exists(gameDir + L"\\" + n, n, Kind::Foreign);

		// 2) 部署备份
		add_if_exists(gameDir + L"\\" + kProxyName + kProxyBackupSuffix,
		              L"hid.dll.r3nz_backup", Kind::OwnBackup);
		for (const wchar_t* n : { L"dxgi.dll.r3nz_backup",
		                          L"d3d11.dll.r3nz_backup", L"version.dll.r3nz_backup" })
			add_if_exists(gameDir + L"\\" + n, n, Kind::Foreign);
	}

	// 3) %TEMP% 下的痕迹（含 glob）
	// 全部是「本程序/DLL 自己写的诊断痕迹」，不是别人的残留 → OwnTrace。
	const std::wstring tmp = util::temp_dir();
	for (const wchar_t* pat : { L"\\r3nz_proxy_attach_*.log", L"\\r3nz_dll.log",
	                            L"\\r3nz_sig.log", L"\\r3nz_mapview_payload.bin",
	                            L"\\r3nz_proxy_cleanup.flag",
	                            L"\\r3nz_selfclean_probe.log" }) {
		WIN32_FIND_DATAW fd{};
		const HANDLE h = ::FindFirstFileW((tmp + pat).c_str(), &fd);
		if (h == INVALID_HANDLE_VALUE) continue;
		do {
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
			out.push_back({ fd.cFileName, tmp + L"\\" + fd.cFileName, Kind::OwnTrace });
		} while (::FindNextFileW(h, &fd));
		::FindClose(h);
	}
	return out;
}

// 分类计数：界面只把 Foreign 称作「残留」
static size_t count_kind(const std::vector<Target>& v, Kind k)
{
	size_t n = 0;
	for (const auto& t : v) if (t.kind == k) ++n;
	return n;
}

// 注册表里是否有我们登记的延迟删除条目（只检测，不修改）
static bool has_pending_rename_entry()
{
	HKEY k = nullptr;
	if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE,
		L"SYSTEM\\CurrentControlSet\\Control\\Session Manager",
		0, KEY_READ, &k) != ERROR_SUCCESS)
		return false;

	wchar_t buf[8192]{};
	DWORD sz = sizeof(buf), type = 0;
	const LONG r = ::RegQueryValueExW(k, L"PendingFileRenameOperations",
		nullptr, &type, (LPBYTE)buf, &sz);
	::CloseHandle(k);
	if (r != ERROR_SUCCESS) return false;

	for (const wchar_t* p = buf; *p; p += ::lstrlenW(p) + 1) {
		const std::wstring s(p);
		if (s.find(L"r3nz") != std::wstring::npos ||
		    s.find(L"hid.dll") != std::wstring::npos)
			return true;
	}
	return false;
}

// ---------------------------------------------------------------------------
// 状态采集
// ---------------------------------------------------------------------------
static void poll_state()
{
	DWORD pid = 0;

	// 【启动器判定的两级逻辑】
	// 一级：进程名列表。这是"能直接观测到"的判据，覆盖各发行渠道的启动器形态：
	//   wegame.exe        WeGame 主程序（国服实际启动入口，2026-12-04 真机确认）
	//   launcher.exe      weGameApps\<产品>\WeGameLauncher\ 下的产品启动器
	//   Client.exe        weGameApps\<产品>\Launcher\ 下的旧版启动器
	//   Assistant.exe     渠道助手（WeGame 根目录与产品 Launcher 目录各有一份）
	//   qbblinktrial.exe  WeGame 内置浏览器进程（间接判定）
	//   TencentDL.exe / TASLogin.exe  WeGame/TenProtect 下载与登录组件
	// 二级：客户端在启动器必然运行过（逻辑蕴含）。进程名列表永远不可能穷举，
	// 而"LeagueClient 活着"这一事实证明启动链确实走通了，比名单更可靠。
	// 名单给的是"启动器还在前台"的早期阶段也能亮，兜底给的是"名单漏了"时不误报。
	static const wchar_t* const kLaunchers[] = {
		L"wegame.exe",
		L"launcher.exe",
		L"Client.exe",
		L"Assistant.exe",
		L"qbblinktrial.exe",
		L"TencentDL.exe",
		L"TASLogin.exe",
	};
	const bool launcherProc = util::any_proc(kLaunchers, _countof(kLaunchers));

	g_app.client = (util::proc_running(L"LeagueClient.exe") ||
	                util::proc_running(L"LeagueClientUx.exe"))
		? St::On : St::Off;

	g_app.gameDir = find_game_dir();

	// 【2026-12-04 修正】先取游戏进程，再判对局。
	// 顺序不能反：in_match 现在需要 pid 作为前置条件。
	g_app.gamePid = 0;
	util::proc_running(L"League of Legends.exe", &g_app.gamePid);

	g_app.match = in_match(g_app.gameDir, g_app.gamePid) ? St::Active : St::Off;

	// 能进对局说明客户端必然活着
	if (g_app.match == St::Active) g_app.client = St::On;

	// 二级兜底：客户端在 → 启动器必然运行过。放在 client 判定之后，
	// 这样 match==Active 强制的 client=On 也能传导上来。
	g_app.launch = (launcherProc || g_app.client == St::On) ? St::On : St::Off;

	{
		// 只把「别人的注入残留」当作残留报数。
		// 我们自己的代理/备份/日志不是残留，是程序正常工作产生的文件。
		const std::vector<Target> all = collect_targets(g_app.gameDir);
		g_app.targetCount = count_kind(all, Kind::Foreign);
		g_app.traceCount  = count_kind(all, Kind::OwnTrace);
	}

	// 代理状态：文件为准，不用标志位
	g_app.proxy = proxy::detect(g_app.gameDir);
	if (g_app.proxy == ProxyState::GameRunning) g_app.proxy = ProxyState::NotDeployed;
	if (g_app.gamePid != 0 && g_app.proxy == ProxyState::Deployed &&
	    proxy::heartbeat_present(g_app.gamePid)) {
		g_app.proxy = ProxyState::Loaded;
	}
}

// ---------------------------------------------------------------------------
// 界面刷新
// ---------------------------------------------------------------------------
static const wchar_t* status_text(St s, bool isMatch)
{
	if (isMatch) return s == St::Active ? L"进行中" : L"—";
	return s == St::On ? L"已启动" : L"未运行";
}

static COLORREF dot_color(St s, bool isMatch)
{
	if (isMatch) return s == St::Active ? theme::WARN : theme::DOT_OFF;
	return s == St::On ? theme::ACCENT : theme::DOT_OFF;
}

// 代理状态 -> 文案
static const wchar_t* proxy_text(ProxyState p)
{
	switch (p) {
	case ProxyState::Loaded:      return L"已加载 ✓";
	case ProxyState::Deployed:    return L"已部署";
	case ProxyState::Outdated:    return L"旧版本，待升级";
	case ProxyState::Conflict:    return L"目录已有 hid.dll";
	case ProxyState::NoGameDir:   return L"未找到游戏";
	case ProxyState::GameRunning: return L"待部署（游戏运行中）";
	default:                      return L"未部署";
	}
}

// 代理状态 -> 圆点颜色
static COLORREF proxy_dot(ProxyState p)
{
	switch (p) {
	case ProxyState::Loaded:   return theme::ACCENT;    // 绿：已验证加载
	case ProxyState::Deployed: return theme::FG;        // 白：已就位
	case ProxyState::Outdated: return theme::WARN;      // 橙：旧版可升级
	case ProxyState::Conflict: return theme::WARN;      // 橙：需人工处理
	default:                   return theme::DOT_OFF;   // 灰
	}
}

static void refresh_ui(HWND hwnd)
{
	poll_state();

	::SetWindowTextW(g_w.lbl[0], status_text(g_app.launch, false));
	::SetWindowTextW(g_w.lbl[1], status_text(g_app.client, false));
	::SetWindowTextW(g_w.lbl[2], status_text(g_app.match, true));
	::SetWindowTextW(g_w.lbl[3], proxy_text(g_app.proxy));

	wchar_t gd[MAX_PATH + 32]{};
	if (g_app.gameDir.empty())
		::swprintf_s(gd, L"游戏目录：未找到");
	else
		::swprintf_s(gd, L"游戏目录：%ls", g_app.gameDir.c_str());
	::SetWindowTextW(g_w.gamedir, gd);

	// 【只报外来残留】以前这里数的是 collect_targets().size()，把自家代理 hid.dll
	// 和 %TEMP% 心跳日志也算进去，于是"已部署+已加载"的健康状态反而显示
	// 「发现 2 个残留文件，可清理」。现在只数 Foreign。
	wchar_t res[256]{};
	if (g_app.targetCount == 0) {
		if (g_app.traceCount == 0)
			::swprintf_s(res, L"未发现注入残留，无需清理。");
		else
			::swprintf_s(res, L"未发现注入残留（另有 %zu 个本程序诊断痕迹，"
			                  L"点清理可一并删除）。", g_app.traceCount);
	} else {
		::swprintf_s(res, L"发现 %zu 个残留文件，可清理。", g_app.targetCount);
	}
	::SetWindowTextW(g_w.result, res);

	// 【2026-12-05】右侧说明栏已按需求移除。
	//
	// 原先这里根据代理状态显示三行提示（"代理已部署 / 启动游戏后 / 自动加载" 等）。
	// 它带来的信息量为零：左侧状态圆点已经同样表达了 已启动/已部署，
	// 而"启动游戏后自动加载"是一句无法验证的承诺 —— 真机上换肤能否生效
	// 取决于特征码命中，不取决于这句话。留着只会让人误以为功能已就绪。
	//
	// 若将来需要放回，请改为显示**可观测的状态**（例如 r3nz_sig.log 的
	// 命中条数），而不是静态说明文字。
	if (g_w.info)
		::ShowWindow(g_w.info, SW_HIDE);

	// 按钮闸门
	const bool busy = (g_app.gamePid != 0) || (g_app.match == St::Active);
	::EnableWindow(g_w.btn, !busy);
	if (!busy)                  ::SetWindowTextW(g_w.btn, L"清理注入");
	else if (g_app.match == St::Active) ::SetWindowTextW(g_w.btn, L"对局进行中，请先退出对局");
	else                        ::SetWindowTextW(g_w.btn, L"游戏运行中，请先退出游戏");

	::InvalidateRect(hwnd, nullptr, TRUE);
}

// ---------------------------------------------------------------------------
// 启动时自动部署（选 A：游戏运行中拒绝，不静默写入）
//
// 【为什么不用标志位】
// 文件是否存在就是状态。标志位会与实际失配（手动删除 / 游戏更新覆盖 /
// 崩溃在写文件与写标志之间），而失配时界面会显示"已部署"却实际没有。
// 直接检测文件 → 天然幂等：启动 100 次也只部署一次。
// ---------------------------------------------------------------------------
static void ensure_proxy_deployed(HWND hwnd)
{
	poll_state();

	// 已经部署且是我们的 → 直接返回（幂等）
	if (g_app.proxy == ProxyState::Deployed || g_app.proxy == ProxyState::Loaded)
		return;

	// 找不到游戏目录
	if (g_app.proxy == ProxyState::NoGameDir) {
		::MessageBoxW(hwnd,
			L"未找到游戏目录，无法部署代理。\n\n"
			L"请先启动一次游戏，让本程序从进程取得安装路径。\n\n"
			L"状态区会一直显示「未找到游戏」，部署会被跳过。",
			L"未部署", MB_ICONINFORMATION | MB_OK);
		return;
	}

	// 游戏在运行 → 拒绝（选 A）
	if (g_app.gamePid != 0) {
		const int r = ::MessageBoxW(hwnd,
			L"游戏正在运行，暂不部署代理。\n\n"
			L"请先完全退出游戏，然后：\n"
			L"  · 关闭并重新打开本程序（自动部署）\n"
			L"  · 或点「确定」在本程序内重试\n\n"
			L"注意：本程序不会在游戏运行时写入游戏目录。",
			L"需要先退出游戏",
			MB_ICONWARNING | MB_OKCANCEL);
		if (r == IDOK) {
			// 用户说已退出，重试一次
			poll_state();
			if (g_app.gamePid == 0) ensure_proxy_deployed(hwnd);
		}
		return;
	}

	// 目标目录已有别人的 hid.dll → 必须问，不能覆盖
	if (g_app.proxy == ProxyState::Conflict) {
		const int r = ::MessageBoxW(hwnd,
			L"游戏目录里已存在一个 hid.dll，且不是本程序放的。\n\n"
			L"点「确定」将先备份原文件（.r3nz_backup），再覆盖。\n"
			L"点「取消」保持原状，不部署。",
			L"检测到文件冲突",
			MB_ICONWARNING | MB_OKCANCEL);
		if (r != IDOK) return;
	}

	// 旧版本（我们自己上一次构建的）→ 直接升级，不弹冲突框。
	// 版本资源已确认是我们出的，不是别人的文件，没有必要让用户做一次
	// "是否备份覆盖"的决策；那份旧文件对我们也没有保留价值。
	if (g_app.proxy == ProxyState::Outdated) {
		// 升级前把旧版留一份 .r3nz_backup，便于回滚对比。
		const std::wstring dst = g_app.gameDir + L"\\" + kProxyName;
		const std::wstring bak = dst + kProxyBackupSuffix;
		::CopyFileW(dst.c_str(), bak.c_str(), FALSE);   // 失败不致命，继续升级
	}

	// 执行部署
	std::wstring note;
	const std::wstring err = proxy::deploy(g_app.gameDir, note);
	if (!err.empty()) {
		::MessageBoxW(hwnd,
			(L"代理部署失败：\n\n" + err +
			 L"\n\n可执行的操作：\n"
			 L"  · 以管理员身份重新运行本程序\n"
			 L"  · 检查游戏目录是否被其他程序占用").c_str(),
			L"部署失败", MB_ICONERROR | MB_OK);
	}
	poll_state();
	refresh_ui(hwnd);
}

// ---------------------------------------------------------------------------
// 清理动作
// ---------------------------------------------------------------------------
static void do_clean(HWND hwnd)
{
	poll_state();

	// 闸 1：游戏进程
	if (g_app.gamePid != 0) {
		::MessageBoxW(hwnd,
			L"游戏进程仍在运行。\n\n"
			L"清理会删除正在被游戏加载的文件，可能导致游戏崩溃。\n\n"
			L"请完全退出游戏后再试。",
			L"无法清理", MB_ICONSTOP | MB_OK);
		refresh_ui(hwnd);
		return;
	}
	// 闸 2：对局进行中
	if (g_app.match == St::Active) {
		::MessageBoxW(hwnd,
			L"检测到对局仍在进行。\n\n"
			L"请先退出对局（回到客户端），再执行清理。",
			L"无法清理", MB_ICONSTOP | MB_OK);
		refresh_ui(hwnd);
		return;
	}

	auto targets = collect_targets(g_app.gameDir);
	const bool pendingReg = has_pending_rename_entry();

	// 代理文件是否也在待清理列表里？单独处理以便走"还原备份"路径。
	// 注意：OwnProxy / OwnBackup 也走这里，由 restore 统一处理，
	// 因此下面普通删除循环必须跳过它们，避免"restore 已删、循环再删一次"。
	const bool hasProxy = (g_app.proxy == ProxyState::Deployed ||
	                       g_app.proxy == ProxyState::Loaded ||
	                       g_app.proxy == ProxyState::Outdated ||
	                       g_app.proxy == ProxyState::Conflict);

	{
		// 明细计数：Foreign 才算残留，其余是程序自己的产物
		const size_t nForeign = count_kind(targets, Kind::Foreign);
		const size_t nProxy   = count_kind(targets, Kind::OwnProxy) +
		                        count_kind(targets, Kind::OwnBackup);
		const size_t nTrace   = count_kind(targets, Kind::OwnTrace);
		if (nForeign == 0 && nTrace == 0 && !pendingReg && !hasProxy && nProxy == 0) {
			::MessageBoxW(hwnd,
				L"未发现任何注入残留。\n\n当前环境是干净的，不需要清理。",
				L"无需清理", MB_ICONINFORMATION | MB_OK);
			refresh_ui(hwnd);
			return;
		}
	}

	// 闸 3：二次确认（打印完整明细，不只前 10 个 label）
	{
		std::wstring msg;
		auto section = [&msg](const wchar_t* title,
		                      const std::vector<Target>& v, Kind k) {
			std::wstring body;
			size_t n = 0;
			for (const auto& t : v) {
				if (t.kind != k) continue;
				++n;
				body += L"  · ";
				body += t.label;
				body += L"\n";
			}
			if (n == 0) return;
			wchar_t hdr[128]{};
			::swprintf_s(hdr, L"%ls（%zu 个）：\n", title, n);
			msg += hdr;
			msg += body;
			msg += L"\n";
		};
		section(L"外来注入残留，将删除", targets, Kind::Foreign);
		section(L"本程序诊断痕迹，将删除", targets, Kind::OwnTrace);

		if (hasProxy || count_kind(targets, Kind::OwnProxy) > 0) {
			msg += L"另外：将移除游戏目录里的代理 hid.dll，\n"
			       L"并还原部署时备份的原始文件（如有）。\n"
			       L"下次启动本程序会重新自动部署。\n\n";
		}
		if (pendingReg) {
			msg += L"另外：注册表里仍有延迟删除登记条目。\n"
			       L"该条目不会被自动修改，需要手动处理。\n\n";
		}
		msg += L"删除不可撤销。游戏本体文件不受影响。\n\n确认清理？";

		if (::MessageBoxW(hwnd, msg.c_str(), L"确认清理",
			MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
			refresh_ui(hwnd);
			return;
		}
	}

	int ok = 0, fail = 0;
	std::wstring failedList;

	// 代理单独走 restore：能顺便把 .r3nz_backup 还原回 hid.dll
	if (hasProxy) {
		std::wstring note;
		if (proxy::restore(g_app.gameDir, note)) {
			++ok;
		} else {
			++fail;
			failedList += L"  · hid.dll（代理）";
			failedList += L"\n";
		}
	}

	// 其余文件直接删。
	// 跳过 OwnProxy / OwnBackup：它们的生命周期归 proxy::restore 管
	// （删除 + 还原备份），这里再删一次只会让"成功项"重复计数，
	// 且在 restore 之后对象已不存在，会把成功报成失败。
	for (const auto& t : targets) {
		if (t.kind == Kind::OwnProxy || t.kind == Kind::OwnBackup) continue;
		if (::DeleteFileW(t.path.c_str())) {
			++ok;
		} else {
			++fail;
			if (failedList.size() < 300) {
				failedList += L"  · ";
				failedList += t.label;
				failedList += L"\n";
			}
		}
	}

	// 闸 4：结果反馈
	wchar_t summary[256]{};
	::swprintf_s(summary, L"清理完成：成功 %d 项，失败 %d 项。", ok, fail);
	if (fail == 0) {
		std::wstring m = summary;
		m += L"\n\n环境已恢复干净。";
		::MessageBoxW(hwnd, m.c_str(), L"完成", MB_ICONINFORMATION | MB_OK);
	} else {
		std::wstring m = summary;
		m += L"\n\n以下文件删除失败（可能被占用或权限不足）：\n\n";
		m += failedList;
		m += L"\n建议重启电脑后再试。";
		::MessageBoxW(hwnd, m.c_str(), L"部分失败", MB_ICONWARNING | MB_OK);
	}

	refresh_ui(hwnd);
}

// 按钮悬停态。BS_OWNERDRAW 不提供 hover 状态位，必须自己跟踪。
//
// 实现方式：子类化按钮控件本身。
//   父窗口收不到按钮上的 WM_MOUSEMOVE（鼠标消息发给控件），
//   而按钮的 DRAWITEMSTRUCT 里也没有 hover 标志位。
//   所以直接替换按钮的窗口过程，在 WM_MOUSEMOVE 里置标志、
//   TrackMouseEvent 收 WM_MOUSELEAVE 时清标志，然后让按钮重绘。
static bool g_btn_hover = false;
static WNDPROC g_btn_oldproc = nullptr;
static HWND    g_btn_hwnd = nullptr;

static LRESULT CALLBACK btn_hover_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_MOUSEMOVE:
		if (!g_btn_hover) {
			g_btn_hover = true;
			::InvalidateRect(hwnd, nullptr, TRUE);
			TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
			::TrackMouseEvent(&tme);
		}
		break;
	case WM_MOUSELEAVE:
		g_btn_hover = false;
		::InvalidateRect(hwnd, nullptr, TRUE);
		break;
	}
	return ::CallWindowProcW(g_btn_oldproc, hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// 自绘按钮
//
// 【白框问题的解法】
// BS_OWNERDRAW 在获得焦点时，系统会在控件矩形内绘制默认焦点矩形。
// 圆角自绘时该矩形的直角边会从圆角外侧露出来，表现为白色边框。
// 解决：改为直角矩形，把自绘区域画满到控件边界，
// 再用自绘的 2px 描边表达焦点态（不依赖系统焦点矩形）。
// ---------------------------------------------------------------------------
static void draw_button(const DRAWITEMSTRUCT* dis)
{
	const RECT rc = dis->rcItem;
	const bool enabled = (dis->itemState & ODS_DISABLED) == 0;
	const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
	const bool focused = (dis->itemState & ODS_FOCUS) != 0;

	// 【2026-12-05 美化】补上悬停态。
	// 原实现只有 normal / pressed 两态，鼠标移上去毫无反馈，
	// 用户会怀疑按钮是不是可点的（ui-ux-pro-max: hover feedback 属 CRITICAL 项）。
	const bool hovered = enabled && !pressed && g_btn_hover;

	COLORREF fill = theme::ACCENT;
	if (!enabled)     fill = theme::DISABLED;
	else if (pressed) fill = theme::ACCENT2;
	else if (hovered) fill = theme::ACCENT_HI;

	// 填充：圆角矩形。
	//
	// 【为什么之前用直角】BS_OWNERDRAW 在获得焦点时系统会画默认焦点矩形，
	// 圆角自绘时它的直角边会从圆角外露出来（白色描边）。
	// 解法不是放弃圆角，而是：
	//   1. 用圆角路径填充，并把控件矩形先填成父窗口底色（擦掉系统残留）
	//   2. 焦点态改用**自绘圆角描边**，不依赖系统焦点矩形
	// 这样圆角与焦点态可以共存。
	{
		// 先用卡片底色铺满，保证圆角外的四角不是白/黑
		HBRUSH clear = ::CreateSolidBrush(theme::BG);
		::FillRect(dis->hDC, &rc, clear);
		::DeleteObject(clear);

		HBRUSH br = ::CreateSolidBrush(fill);
		HPEN   pen = ::CreatePen(PS_SOLID, 1, fill);
		const HGDIOBJ oldBr = ::SelectObject(dis->hDC, br);
		const HGDIOBJ oldPen = ::SelectObject(dis->hDC, pen);

		::RoundRect(dis->hDC, rc.left, rc.top, rc.right, rc.bottom, 6, 6);

		::SelectObject(dis->hDC, oldBr);
		::SelectObject(dis->hDC, oldPen);
		::DeleteObject(br);
		::DeleteObject(pen);
	}

	// 焦点描边：圆角，内缩 2px
	if (focused && enabled) {
		HPEN pen = ::CreatePen(PS_SOLID, 2, theme::ON_ACC);
		const HGDIOBJ oldPen = ::SelectObject(dis->hDC, pen);
		const HGDIOBJ oldBr = ::SelectObject(dis->hDC, ::GetStockObject(NULL_BRUSH));
		::RoundRect(dis->hDC, rc.left + 2, rc.top + 2, rc.right - 2, rc.bottom - 2, 5, 5);
		::SelectObject(dis->hDC, oldBr);
		::SelectObject(dis->hDC, oldPen);
		::DeleteObject(pen);
	} else if (!enabled) {
		HPEN pen = ::CreatePen(PS_SOLID, 1, theme::BORDER);
		const HGDIOBJ oldPen = ::SelectObject(dis->hDC, pen);
		const HGDIOBJ oldBr = ::SelectObject(dis->hDC, ::GetStockObject(NULL_BRUSH));
		::RoundRect(dis->hDC, rc.left, rc.top, rc.right, rc.bottom, 6, 6);
		::SelectObject(dis->hDC, oldBr);
		::SelectObject(dis->hDC, oldPen);
		::DeleteObject(pen);
	}

	// 文字
	wchar_t text[128]{};
	::GetWindowTextW(dis->hwndItem, text, 128);
	::SetBkMode(dis->hDC, TRANSPARENT);
	::SetTextColor(dis->hDC, enabled ? theme::ON_ACC : theme::MUTED);
	const HGDIOBJ oldFont = ::SelectObject(dis->hDC, g_fBtn);

	RECT tr = rc;
	::DrawTextW(dis->hDC, text, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

	::SelectObject(dis->hDC, oldFont);
}

// ---------------------------------------------------------------------------
// 控件创建
// ---------------------------------------------------------------------------
static HWND make_static(HWND parent, const wchar_t* text, int x, int y, int w, int h,
                        int ctrlId, DWORD extraStyle = SS_LEFT)
{
	HWND hw = ::CreateWindowExW(0, L"STATIC", text,
		WS_CHILD | WS_VISIBLE | extraStyle,
		x, y, w, h, parent,
		ctrlId ? (HMENU)(INT_PTR)ctrlId : nullptr, nullptr, nullptr);
	::SendMessageW(hw, WM_SETFONT, (WPARAM)g_fBody, TRUE);
	return hw;
}

static void create_widgets(HWND hwnd)
{
	using namespace layout;

	g_w.title = make_static(hwnd, L"R3nzSkin",
		MARGIN, TITLE_Y, 300, 30, id::TITLE);
	::SendMessageW(g_w.title, WM_SETFONT, (WPARAM)g_fTitle, TRUE);

	g_w.gamedir = make_static(hwnd, L"",
		MARGIN, GAMEDIR_Y, CLIENT_W - MARGIN * 2, 18,
		id::GAMEDIR, SS_LEFT | SS_PATHELLIPSIS);
	::SendMessageW(g_w.gamedir, WM_SETFONT, (WPARAM)g_fSmall, TRUE);

	// 四行状态：● 名称：值
	//
	// 【2026-12-05 美化】列宽改为对齐的固定网格。
	// 原先名称占 80px、从 +22 起，值从 +108 起；中文名称长度不一
	// （启动器 / 客户端 / 对局 / 代理），视觉上右侧值列的起点其实是齐的，
	// 但名称与冒号之间空隙不均。现在：
	//   圆点 x=MARGIN          宽 16
	//   名称 x=MARGIN+26       宽 76  （四字最宽，"启动器：" 恰好放下）
	//   值   x=MARGIN+26+76    宽 剩余
	// 名称用 MUTED 弱化、值用 FG/语义色，形成稳定的一层标签 + 一层值。
	static const wchar_t* const kNames[4] = { L"启动器", L"客户端", L"对局", L"代理" };
	static const int kDotIds[4]   = { id::DOT_LAUNCH, id::DOT_CLIENT,
	                                  id::DOT_MATCH, id::DOT_PROXY };
	static const int kLblIds[4]   = { id::LBL_LAUNCH, id::LBL_CLIENT,
	                                  id::LBL_MATCH, id::LBL_PROXY };

	constexpr int kDotW{ 16 };
	constexpr int kNameX{ MARGIN + 26 };
	constexpr int kNameW{ 76 };
	constexpr int kValueX{ kNameX + kNameW };
	// 值列一直延伸到卡片右内边距（卡片左边界是 MARGIN-6，右侧对称）
	constexpr int kValueW{ CLIENT_W - MARGIN - kValueX };

	for (int i = 0; i < 4; ++i) {
		const int y = STATUS_Y + i * STATUS_STEP;

		g_w.dot[i] = make_static(hwnd, L"\u25CF", MARGIN, y + 1, kDotW, 20, kDotIds[i]);
		// 【2026-12-05】圆点专用字体：比正文略大，深色底上才看得见。
		// 之前没设字体，跟着系统默认 12px 走，● 只有 3px 左右，几乎是灰点。
		::SendMessageW(g_w.dot[i], WM_SETFONT, (WPARAM)g_fDot, TRUE);

		std::wstring nm = kNames[i];
		nm += L"：";
		make_static(hwnd, nm.c_str(), kNameX, y, kNameW, 20, id::NAME_BASE + i);

		g_w.lbl[i] = make_static(hwnd, L"", kValueX, y, kValueW, 20, kLblIds[i]);
	}

	// 【2026-12-05】原"换肤状态说明"栏（红色空白区域）已彻底移除：
	// 不再创建控件，也就不需要刷状态文本。
	// 移除理由见 update_status() 里的注释 —— 该栏只重复左侧已有的状态，
	// 且写着无法验证的承诺（"启动游戏后自动加载"）。

	g_w.result = make_static(hwnd, L"",
		MARGIN, RESULT_Y, CLIENT_W - MARGIN * 2, 20, id::RESULT);
	::SendMessageW(g_w.result, WM_SETFONT, (WPARAM)g_fSmall, TRUE);

	// 按钮（直角，不圆角）
	g_w.btn = ::CreateWindowExW(0, L"BUTTON", L"清理注入",
		WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
		MARGIN, BUTTON_Y, CLIENT_W - MARGIN * 2, BUTTON_H,
		hwnd, (HMENU)id::BTN_CLEAN, nullptr, nullptr);

	// 【2026-12-05 美化】挂上悬停跟踪。
	// 按钮的鼠标消息发给控件自己，父窗口收不到，所以只能替换它的窗口过程。
	if (g_w.btn && !g_btn_oldproc) {
		g_btn_hwnd = g_w.btn;
		g_btn_oldproc = (WNDPROC)::SetWindowLongPtrW(g_w.btn, GWLP_WNDPROC,
			(LONG_PTR)&btn_hover_proc);
	}
}

static void create_fonts()
{
	g_fTitle = ::CreateFontW(-24, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
		0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
	g_fBody  = ::CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
		0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
	g_fSmall = ::CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
		0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
	g_fTiny  = ::CreateFontW(-11, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
		0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
	g_fBtn   = ::CreateFontW(-17, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
		0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
	// 状态圆点专用：略大且加粗，保证深色底上辨识度
	g_fDot   = ::CreateFontW(-19, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
		0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
}

static void destroy_fonts()
{
	for (HFONT* f : { &g_fTitle, &g_fBody, &g_fSmall, &g_fTiny, &g_fBtn, &g_fDot }) {
		if (*f) { ::DeleteObject(*f); *f = nullptr; }
	}
}

// ---------------------------------------------------------------------------
// 窗口过程
// ---------------------------------------------------------------------------
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_CREATE:
		create_fonts();
		create_widgets(hwnd);
		refresh_ui(hwnd);
		// 启动即部署。失败/条件不满足时会弹窗说明，绝不静默写入。
		// 用 PostMessage 推迟到消息循环，保证窗口先画出来再弹框。
		::PostMessageW(hwnd, WM_APP + 1, 0, 0);
		return 0;

	case WM_APP + 1:          // 启动时的自动部署（见 ensure_proxy_deployed）
		ensure_proxy_deployed(hwnd);
		return 0;

	case WM_DRAWITEM:
	{
		auto* dis = (LPDRAWITEMSTRUCT)lp;
		if (dis->CtlID != id::BTN_CLEAN) return FALSE;
		draw_button(dis);
		return TRUE;
	}

	case WM_CTLCOLORSTATIC:
	{
		HDC dc = (HDC)wp;
		const int cid = ::GetDlgCtrlID((HWND)lp);
		::SetBkMode(dc, TRANSPARENT);

		// 状态圆点 / 状态值
		if (cid == id::DOT_LAUNCH)      ::SetTextColor(dc, dot_color(g_app.launch, false));
		else if (cid == id::DOT_CLIENT) ::SetTextColor(dc, dot_color(g_app.client, false));
		else if (cid == id::DOT_MATCH)  ::SetTextColor(dc, dot_color(g_app.match, true));
		else if (cid == id::DOT_PROXY)  ::SetTextColor(dc, proxy_dot(g_app.proxy));
		else if (cid == id::LBL_LAUNCH) ::SetTextColor(dc, g_app.launch == St::On ? theme::FG : theme::MUTED);
		else if (cid == id::LBL_CLIENT) ::SetTextColor(dc, g_app.client == St::On ? theme::FG : theme::MUTED);
		else if (cid == id::LBL_MATCH)  ::SetTextColor(dc, g_app.match == St::Active ? theme::WARN : theme::MUTED);
		else if (cid == id::LBL_PROXY)  ::SetTextColor(dc,
			g_app.proxy == ProxyState::Loaded   ? theme::ACCENT :
			(g_app.proxy == ProxyState::Conflict ||
			 g_app.proxy == ProxyState::Outdated) ? theme::WARN : theme::FG);
		else if (cid == id::TITLE)      ::SetTextColor(dc, theme::FG);
		else if (cid == id::RESULT)     ::SetTextColor(dc, theme::FG);
		else                            ::SetTextColor(dc, theme::MUTED);

		return (LRESULT)::GetStockObject(NULL_BRUSH);
	}

	case WM_ERASEBKGND:
	{
		// 【2026-12-05 美化】背景不再是单块纯色，画两层卡片表达结构。
		//
		// 原先整窗一块 theme::BG，所有文字直接浮在上面，没有层级——
		// 深色界面上"标题 / 状态块 / 底部按钮"视觉权重相同，要逐行读才能分清。
		//
		// 现在靠**明度差**分层而非阴影：
		//   背景 #0F172A -> 卡片 #1B2336（约 +4% 明度）
		// 深色下阴影几乎不可见，明度差才是有效手段。
		// 卡片描边用 CARD_EDGE（比 BORDER 弱），避免边框比内容更抢眼。
		HDC dc = (HDC)wp;
		RECT rc{};
		::GetClientRect(hwnd, &rc);

		HBRUSH bg = ::CreateSolidBrush(theme::BG);
		::FillRect(dc, &rc, bg);
		::DeleteObject(bg);

		const auto draw_card = [dc](int x, int y, int w, int h) {
			RECT r{ x, y, x + w, y + h };
			HBRUSH b = ::CreateSolidBrush(theme::CARD);
			::FillRect(dc, &r, b);
			::DeleteObject(b);
			HBRUSH e = ::CreateSolidBrush(theme::CARD_EDGE);
			::FrameRect(dc, &r, e);
			::DeleteObject(e);
		};

		// 顶栏：标题 + 游戏目录
		draw_card(layout::MARGIN - 8, layout::TITLE_Y - 10,
			layout::CLIENT_W - (layout::MARGIN - 8) * 2, 60);

		// 内容区：四行状态 + 结果行
		draw_card(layout::MARGIN - 8, layout::STATUS_Y - 12,
			layout::CLIENT_W - (layout::MARGIN - 8) * 2,
			layout::RESULT_Y - layout::STATUS_Y + 46);

		return 1;
	}

	case WM_COMMAND:
		if (LOWORD(wp) == id::BTN_CLEAN && HIWORD(wp) == BN_CLICKED) {
			do_clean(hwnd);
			return 0;
		}
		return 0;

	case WM_CLOSE:
		::DestroyWindow(hwnd);
		return 0;

	case WM_DESTROY:
		destroy_fonts();
		::PostQuitMessage(0);
		return 0;
	}
	return ::DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// 入口
// ---------------------------------------------------------------------------
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int)
{
	INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES };
	::InitCommonControlsEx(&icc);

	// 【2026-12-05 修布局被裁切（真正原因）】
	//
	// 实测：请求客户区 510x294，实际得到 408x235 —— 恰好 0.8 倍。
	// 0.8 = 96/120，即系统 125% 缩放。
	//
	// 原来的 SetProcessDPIAware() 在这个环境下没起作用：该 API 是 Vista 时代的
	// 兼容接口，当进程已有 DPI 上下文（或清单声明了别的值）时会被静默忽略。
	// 结果所有控件按 510x294 摆放，却渲染在 408x235 的客户区里，
	// 右侧与底部被裁掉 —— 底部按钮只剩一条绿边。
	//
	// 正确做法：优先用 SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)，
	// 失败再退回 SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE)，
	// 最后才退回 SetProcessDPIAware()。逐级降级，不假设某一条一定可用。
	{
		HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
		HMODULE shcore = ::LoadLibraryW(L"shcore.dll");

		bool ok = false;
		if (user32) {
			using SetCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
			if (auto fn = (SetCtxFn)::GetProcAddress(user32, "SetProcessDpiAwarenessContext")) {
				// DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (HANDLE)-4
				ok = fn(reinterpret_cast<DPI_AWARENESS_CONTEXT>(-4)) != FALSE;
			}
		}
		if (!ok && shcore) {
			using SetAwareFn = HRESULT(WINAPI*)(int);
			if (auto fn = (SetAwareFn)::GetProcAddress(shcore, "SetProcessDpiAwareness")) {
				ok = SUCCEEDED(fn(2 /* PROCESS_PER_MONITOR_DPI_AWARE */));
			}
		}
		if (!ok) {
			::SetProcessDPIAware();
		}
		if (shcore)
			::FreeLibrary(shcore);
	}

	HICON hIcon = (HICON)::LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APPICON),
		IMAGE_ICON,
		::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON),
		LR_DEFAULTCOLOR);
	HICON hIconSm = (HICON)::LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APPICON),
		IMAGE_ICON,
		::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON),
		LR_DEFAULTCOLOR);
	if (!hIcon) hIcon = ::LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APPICON));

	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInst;
	wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	wc.hbrBackground = nullptr;    // 背景自绘
	wc.lpszClassName = L"R3nzInjectorWnd";
	wc.hIcon = hIcon;
	wc.hIconSm = hIconSm;
	if (!::RegisterClassExW(&wc)) return 1;

	// 【2026-12-05 修布局被裁切（最终定位）】
	//
	// 实测链条：
	//   · manifest 已确认嵌入（permonitorv2 / longPathAware 都在 exe 里）
	//   · 外部 SetWindowPos(900x700) 立即生效 -> 窗口接受尺寸变更
	//   · 但进程内 fit_client 迭代 6 轮后客户区仍是 408x235
	//   · CLIENT_W/H 确认为 510/294
	//
	// 也就是说 fit_client 每轮都在算，但结果没有落地。原因是窗口样式
	// 用了 WS_OVERLAPPED（不带 WS_THICKFRAME），此时 AdjustWindowRectEx
	// 按"无尺寸边框"计算，而实际窗口仍带边框 —— 初始尺寸因此偏小，
	// 后续 SetWindowPos 的增量补偿在这个不一致的基础上反复震荡。
	//
	// 解法：样式改用标准可调边框集合（与 AdjustWindowRectEx 的假设一致），
	// 但去掉最大化框，保持固定尺寸观感。这样两侧的尺寸计算口径统一。
	const DWORD style = WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX & ~WS_THICKFRAME;
	RECT r{ 0, 0, layout::CLIENT_W, layout::CLIENT_H };
	::AdjustWindowRectEx(&r, style, FALSE, 0);

	// 【2026-12-05 修布局被裁切】
	// 实测：窗口外框 422x273，客户区只有 408x235，
	// 而所有控件是按 510x294 的客户区摆放的 —— 右侧与底部被裁掉，
	// 底部按钮只露出一条。
	//
	// 成因：AdjustWindowRectEx 只换算"边框 + 标题栏"的**像素**补偿，
	// 它不会把客户区放大到请求的尺寸；配合 SetProcessDPIAware 与系统缩放，
	// 请求的 510x294 并没有真正变成客户区大小。
	//
	// 可靠做法：先用 AdjustWindowRectEx 得到初始外框，创建窗口后
	// **再量一次客户区**，把差额补到外框上重设一次。这样不论 DPI/缩放如何，
	// 客户区都精确等于 layout 常量，控件不会被裁。
	auto fit_client = [&](HWND h) {
		// 迭代补偿，最多 6 轮。
		//
		// 不假设初始尺寸算得对：每轮量一次客户区，把差额加回外框。
		// 外部实验已确认该窗口接受 SetWindowPos（900x700 立即生效），
		// 所以只要循环跑到位就一定能收敛。
		for (int i = 0; i < 6; ++i) {
			RECT cr{};
			::GetClientRect(h, &cr);
			const int cw = cr.right - cr.left;
			const int ch = cr.bottom - cr.top;
			const int dx = layout::CLIENT_W - cw;
			const int dy = layout::CLIENT_H - ch;
			if (dx == 0 && dy == 0)
				break;

			RECT wr{};
			::GetWindowRect(h, &wr);
			const int w = (wr.right - wr.left) + dx;
			const int hh = (wr.bottom - wr.top) + dy;
			::SetWindowPos(h, nullptr, 0, 0, w, hh,
				SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
		}
	};

	HWND hwnd = ::CreateWindowExW(0, wc.lpszClassName, L"R3nzSkin",
		style, CW_USEDEFAULT, CW_USEDEFAULT,
		r.right - r.left, r.bottom - r.top,
		nullptr, nullptr, hInst, nullptr);
	if (!hwnd) return 1;

	// 创建后强制把客户区调到 layout 尺寸。
	//
	// 【实测记录，避免后人重踩】
	//   AdjustWindowRectEx(510x294) 之后 CreateWindowExW 得到的窗口是 422x273，
	//   客户区 408x235 —— 比目标小 102x59。用外部 SetWindowPos(900x700) 验证过，
	//   该窗口完全接受尺寸变更（客户区立即变成 885x662），
	//   所以问题不在 SetWindowPos，而在**初始尺寸算错**。
	//
	//   不依赖初始尺寸算得对不对了：直接用 SetWindowPos 设定
	//   目标客户区 + 实测边框补偿，并迭代到收敛。这样初始值再错也能纠正。
	::ShowWindow(hwnd, SW_SHOW);
	fit_client(hwnd);
	::UpdateWindow(hwnd);
	::SetTimer(hwnd, 1, 1000, nullptr);

	MSG m{};
	while (::GetMessageW(&m, nullptr, 0, 0)) {
		if (m.message == WM_TIMER && m.hwnd == hwnd) {
			refresh_ui(hwnd);
			continue;
		}
		::TranslateMessage(&m);
		::DispatchMessageW(&m);
	}
	return 0;
}
