// keepalive.exe -- "R3nzSkin 注入程序"：hid.dll 部署 + 后台守护（原生 Win32 单文件 EXE）
//
// 对外显示名：R3nzSkin 注入程序（发布包内文件名 R3nzSkin注入程序.exe；内部仍用
// keepalive.exe 便于构建脚本保持纯 ASCII、登录自启路径保持纯 ASCII）。
//   双击（无参数）      -> 图形界面（安装 / 刷新状态 / 卸载）
//   -Install            -> 备份 hid.dll、放回、按需后台起守护；默认不写登录自启
//   -InstallStartup     -> 配合 -Install：显式写中性名登录自启 HidKeepAlive.cmd
//   -Watch              -> 守护本体（无窗口）：等待游戏进程出现 -> 运行期间补回 ->
//                          游戏退出即自动结束；等待超过 -GameWaitMs 仍无游戏也结束
//   -Status             -> 只报告状态（含 hid.dll 版本），不写文件
//   -Uninstall          -> 停守护、删启动项（中性名与旧版品牌名）、删游戏目录中本程序的 hid.dll、删安装目录
//   -GameDir/-Backup/-TargetRoot/-StartupDir/-Config/-IntervalMs/-Log
//   -ProcName/-GameWaitMs/-Persistent（-Persistent 仅显式自启启动项使用）
//   -NoStartup（旧调用兼容，现为默认）/-NoLaunch/-Gui/-GuiSelfTest
//
// 安全约束保持不变：
//   1. 只在目标 hid.dll 不存在时写入 -> 绝不覆盖客户端放回的官方文件
//   2. 原子写：先 .tmp 再 MoveFile -> 游戏不会读到半写 DLL
//   3. 只碰 Game\hid.dll 这一个路径
//   4. 安装只写文件，不建计划任务、不写注册表；默认不写登录自启
//   5. 升级跟随：游戏目录里换成我们的新版构建时，备份自动更新
//   6. 守护不隐藏：普通进程、无窗口；只读枚举进程名判断游戏是否在运行

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <winver.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cwctype>
#include <string.h>
#include <string>
#include <vector>

// ---------------------------------------------------------------- 全局

static const wchar_t* kDefaultProcName = L"League of Legends.exe";
static const int kDefaultGameWaitMs = 120000;

struct Options {
    bool install = false;
    bool watch = false;
    bool status = false;
    bool uninstall = false;
    bool gui = false;
    bool guiSelfTest = false;
    bool installStartup = false;   // R2：默认不写登录自启；-InstallStartup 才写（中性名）
    bool persistent = false;       // 仅显式自启的启动项使用：登录后一直等到游戏出现
    bool noLaunch = false;
    std::wstring gameDir;
    std::wstring backup;
    std::wstring targetRoot;
    std::wstring startupDir;
    std::wstring config;
    std::wstring log;
    std::wstring procName;         // 空 = 默认 League of Legends.exe（-ProcName 覆盖）
    int intervalMs = 250;   // 2027-01-01 降痕：默认轮询由 50ms 放宽到 250ms（仍足够在预检删文件后补回）
    int gameWaitMs = kDefaultGameWaitMs;  // -Watch 等待游戏出现的窗口；0=立即判断
};

static Options g_opt;
static HINSTANCE g_inst = nullptr;
static std::wstring g_selfPath;
static std::wstring g_selfDir;

// ---------------------------------------------------------------- 基础工具

static std::wstring Format(const wchar_t* fmt, ...)
{
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    return buf;
}

static std::wstring Lower(std::wstring s)
{
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static std::wstring Trim(const std::wstring& s)
{
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

static bool EqualsNoCase(const std::wstring& a, const std::wstring& b)
{
    return Lower(a) == Lower(b);
}

static std::wstring Join(const std::wstring& a, const std::wstring& b)
{
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}

static std::wstring DirName(const std::wstring& p)
{
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L"";
    return p.substr(0, pos);
}

static std::wstring FileName(const std::wstring& p)
{
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return p;
    return p.substr(pos + 1);
}

static bool FileExists(const std::wstring& p)
{
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool DirExists(const std::wstring& p)
{
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool ReadAllBytes(const std::wstring& p, std::vector<unsigned char>& out)
{
    out.clear();
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize((size_t)sz.QuadPart);
    DWORD total = 0;
    while (total < out.size()) {
        DWORD got = 0;
        DWORD want = (DWORD)std::min<size_t>(out.size() - total, 1u << 20);
        if (!ReadFile(h, out.data() + total, want, &got, nullptr) || got == 0) break;
        total += got;
    }
    CloseHandle(h);
    out.resize(total);
    return true;
}

static bool WriteAllText(const std::wstring& p, const std::wstring& text, bool utf8Bom = false)
{
    std::wstring dir = DirName(p);
    if (!dir.empty() && !DirExists(dir)) CreateDirectoryW(dir.c_str(), nullptr);
    int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string bytes(n, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &bytes[0], n, nullptr, nullptr);
    std::string data;
    if (utf8Bom) data += "\xEF\xBB\xBF";
    data += bytes;
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    BOOL ok = WriteFile(h, data.data(), (DWORD)data.size(), &w, nullptr);
    CloseHandle(h);
    return ok && w == data.size();
}

static std::wstring ReadTextAuto(const std::wstring& p, bool& ok)
{
    ok = false;
    std::vector<unsigned char> b;
    if (!ReadAllBytes(p, b)) return L"";
    ok = true;
    if (b.empty()) return L"";
    if (b.size() >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) {
        int n = MultiByteToWideChar(CP_UTF8, 0, (const char*)b.data() + 3, (int)b.size() - 3,
            nullptr, 0);
        std::wstring w(n, L'\0');
        if (n > 0) MultiByteToWideChar(CP_UTF8, 0, (const char*)b.data() + 3, (int)b.size() - 3,
            &w[0], n);
        return w;
    }
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)b.data(), (int)b.size(), nullptr, 0);
    if (n > 0) {
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)b.data(), (int)b.size(), &w[0], n);
        return w;
    }
    n = MultiByteToWideChar(CP_ACP, 0, (const char*)b.data(), (int)b.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    if (n > 0) MultiByteToWideChar(CP_ACP, 0, (const char*)b.data(), (int)b.size(), &w[0], n);
    return w;
}

static bool FilesEqual(const std::wstring& a, const std::wstring& b)
{
    WIN32_FILE_ATTRIBUTE_DATA da{}, db{};
    if (!GetFileAttributesExW(a.c_str(), GetFileExInfoStandard, &da)) return false;
    if (!GetFileAttributesExW(b.c_str(), GetFileExInfoStandard, &db)) return false;
    if (da.nFileSizeHigh != db.nFileSizeHigh || da.nFileSizeLow != db.nFileSizeLow) return false;
    std::vector<unsigned char> ba, bb;
    if (!ReadAllBytes(a, ba) || !ReadAllBytes(b, bb)) return false;
    return ba == bb;
}

// ---------------------------------------------------------------- 输出

static void Out(const std::wstring& s)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h == nullptr || h == INVALID_HANDLE_VALUE) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        h = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    if (h == nullptr || h == INVALID_HANDLE_VALUE) return;
    DWORD mode = 0;
    if (GetConsoleMode(h, &mode)) {
        DWORD w = 0;
        WriteConsoleW(h, s.c_str(), (DWORD)s.size(), &w, nullptr);
        return;
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return;
    std::string b(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &b[0], n, nullptr, nullptr);
    DWORD w = 0;
    WriteFile(h, b.data(), (DWORD)b.size(), &w, nullptr);
}

static void OutLine(const std::wstring& s)
{
    Out(s + L"\r\n");
}

// ---------------------------------------------------------------- 路径 / 配置

static std::wstring LocalAppData()
{
    wchar_t buf[MAX_PATH * 2]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, _countof(buf));
    return n > 0 ? std::wstring(buf) : L"";
}

static std::wstring KnownFolder(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
        r = p;
        CoTaskMemFree(p);
    }
    return r;
}

static std::wstring TargetRoot()
{
    if (!g_opt.targetRoot.empty()) return g_opt.targetRoot;
    // Portable fallback used only when %LOCALAPPDATA%\R3nzSkin cannot be
    // written (e.g. security software blocks writing there).
    std::wstring alt = Join(g_selfDir, L"R3nzSkinData");
    if (DirExists(alt)) return alt;
    return Join(LocalAppData(), L"R3nzSkin");
}

static std::wstring StartupDir()
{
    if (!g_opt.startupDir.empty()) return g_opt.startupDir;
    return KnownFolder(FOLDERID_Startup);
}

// R2：默认不写登录自启；显式 -InstallStartup 时使用中性文件名。
static std::wstring StartupCmd() { return Join(StartupDir(), L"HidKeepAlive.cmd"); }
// 旧版本写下的品牌名启动项，仅用于升级/卸载时清理。
static std::wstring LegacyStartupCmd() { return Join(StartupDir(), L"R3nzSkinKeepAlive.cmd"); }
static std::wstring ProcName() { return g_opt.procName.empty() ? std::wstring(kDefaultProcName) : g_opt.procName; }
static std::wstring InstalledExe() { return Join(TargetRoot(), L"keepalive.exe"); }
static std::wstring InstalledDll() { return Join(TargetRoot(), L"hid.dll"); }
static std::wstring InstalledLog() { return Join(TargetRoot(), L"keepalive.log"); }

static std::wstring NowStamp()
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    return Format(L"%04d-%02d-%02d %02d:%02d:%02d.%03d",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
}

static void WriteLog(const std::wstring& msg)
{
    if (g_opt.log.empty()) return;
    std::wstring dir = DirName(g_opt.log);
    if (!dir.empty() && !DirExists(dir)) CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring line = NowStamp() + L"  " + msg + L"\r\n";
    int n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), nullptr, 0, nullptr, nullptr);
    std::string b(n, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), &b[0], n, nullptr, nullptr);
    HANDLE h = CreateFileW(g_opt.log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w = 0;
    WriteFile(h, b.data(), (DWORD)b.size(), &w, nullptr);
    CloseHandle(h);
}

static std::wstring JsonEscape(const std::wstring& s)
{
    std::wstring o;
    for (wchar_t c : s) {
        if (c == L'\\') o += L"\\\\";
        else if (c == L'"') o += L"\\\"";
        else if (c == L'\n') o += L"\\n";
        else if (c == L'\r') o += L"\\r";
        else if (c == L'\t') o += L"\\t";
        else o += c;
    }
    return o;
}

static bool JsonFindString(const std::wstring& t, const std::wstring& key, std::wstring& val)
{
    std::wstring pat = L"\"" + key + L"\"";
    size_t p = t.find(pat);
    if (p == std::wstring::npos) return false;
    p = t.find(L':', p + pat.size());
    if (p == std::wstring::npos) return false;
    ++p;
    while (p < t.size() && iswspace(t[p])) ++p;
    if (p >= t.size() || t[p] != L'"') return false;
    ++p;
    std::wstring o;
    while (p < t.size()) {
        wchar_t c = t[p++];
        if (c == L'"') break;
        if (c == L'\\' && p < t.size()) {
            wchar_t e = t[p++];
            if (e == L'\\') o += L'\\';
            else if (e == L'"') o += L'"';
            else if (e == L'n') o += L'\n';
            else if (e == L'r') o += L'\r';
            else if (e == L't') o += L'\t';
            else if (e == L'u' && p + 4 <= t.size()) {
                unsigned v = 0;
                for (int i = 0; i < 4; ++i) {
                    wchar_t h = t[p++];
                    v <<= 4;
                    if (h >= L'0' && h <= L'9') v |= (unsigned)(h - L'0');
                    else if (h >= L'a' && h <= L'f') v |= (unsigned)(h - L'a' + 10);
                    else if (h >= L'A' && h <= L'F') v |= (unsigned)(h - L'A' + 10);
                }
                o += (wchar_t)v;
            }
        } else {
            o += c;
        }
    }
    val = o;
    return true;
}

static bool JsonFindInt(const std::wstring& t, const std::wstring& key, int& val)
{
    std::wstring pat = L"\"" + key + L"\"";
    size_t p = t.find(pat);
    if (p == std::wstring::npos) return false;
    p = t.find(L':', p + pat.size());
    if (p == std::wstring::npos) return false;
    ++p;
    while (p < t.size() && iswspace(t[p])) ++p;
    int v = 0;
    bool any = false;
    while (p < t.size() && iswdigit(t[p])) {
        v = v * 10 + (t[p] - L'0');
        any = true;
        ++p;
    }
    if (!any) return false;
    val = v;
    return true;
}

static bool WriteWatchConfig(const std::wstring& path)
{
    std::wstring j = L"{\"GameDir\":\"" + JsonEscape(g_opt.gameDir) + L"\",\"Backup\":\"" +
        JsonEscape(InstalledDll()) + L"\",\"Log\":\"" + JsonEscape(InstalledLog()) +
        L"\",\"ProcName\":\"" + JsonEscape(ProcName()) +
        L"\",\"IntervalMs\":" + std::to_wstring(g_opt.intervalMs) + L"}";
    return WriteAllText(path, j, false);
}

static bool LoadWatchConfig(const std::wstring& path)
{
    bool ok = false;
    std::wstring t = ReadTextAuto(path, ok);
    if (!ok) return false;
    std::wstring s;
    if (g_opt.gameDir.empty() && JsonFindString(t, L"GameDir", s)) g_opt.gameDir = s;
    if (g_opt.backup.empty() && JsonFindString(t, L"Backup", s)) g_opt.backup = s;
    if (g_opt.log.empty() && JsonFindString(t, L"Log", s)) g_opt.log = s;
    if (g_opt.procName.empty() && JsonFindString(t, L"ProcName", s)) g_opt.procName = s;
    int iv = 0;
    if (JsonFindInt(t, L"IntervalMs", iv) && iv > 0) g_opt.intervalMs = iv;
    return true;
}

// GameDir recorded by the last -Install (watch.json next to the backup).
// Returns empty when not installed or the folder no longer exists.
static std::wstring ConfigGameDir()
{
    std::wstring cfg = Join(TargetRoot(), L"watch.json");
    bool ok = false;
    std::wstring t = ReadTextAuto(cfg, ok);
    if (!ok) return L"";
    std::wstring s;
    if (!JsonFindString(t, L"GameDir", s)) return L"";
    return DirExists(s) ? s : L"";
}

// ---------------------------------------------------------------- 游戏目录

static bool IsOurBuild(const std::wstring& p);

static void ScanForGame(const std::wstring& dir, int depth, int maxDepth,
    std::vector<std::pair<std::wstring, FILETIME>>& out)
{
    if (depth > maxDepth) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(Join(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring full = Join(dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
            ScanForGame(full, depth + 1, maxDepth, out);
        } else if (_wcsicmp(fd.cFileName, L"League of Legends.exe") == 0) {
            out.emplace_back(dir, fd.ftLastWriteTime);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static std::wstring FindGameDir()
{
    if (!g_opt.gameDir.empty()) return g_opt.gameDir;
    const wchar_t* roots[] = {
        L"D:\\Game", L"D:\\WeGameApps", L"C:\\WeGameApps", L"E:\\WeGameApps", L"F:\\WeGameApps",
        L"C:\\Program Files", L"D:\\Program Files", L"E:\\Game", L"F:\\Game", L"C:\\Game"
    };
    std::vector<std::pair<std::wstring, FILETIME>> cands;
    for (auto r : roots) {
        if (DirExists(r)) ScanForGame(r, 0, 6, cands);
    }
    if (cands.empty()) return L"";
    // Rank candidate installs:
    //   1. already carries OUR hid.dll (the user is actively using it)
    //   2. 国服路径（WeGameApps / WeGame / 英雄联盟 / 腾讯）
    //   3. 外服路径（Riot Games / Riot Client）扣分，避免默认选到外服
    //   4. 同分取 League of Legends.exe 较新的安装
    auto score = [](const std::pair<std::wstring, FILETIME>& c) -> int {
        int s = 0;
        std::wstring dll = Join(c.first, L"hid.dll");
        if (FileExists(dll) && IsOurBuild(dll)) s += 100;
        std::wstring lo = Lower(c.first);
        if (lo.find(L"wegame") != std::wstring::npos ||
            lo.find(L"英雄联盟") != std::wstring::npos ||
            lo.find(L"腾讯") != std::wstring::npos) {
            s += 60;
        }
        if (lo.find(L"riot games") != std::wstring::npos ||
            lo.find(L"riot client") != std::wstring::npos) {
            s -= 60;
        }
        return s;
    };
    auto best = cands.begin();
    int bestScore = score(*best);
    for (auto it = cands.begin() + 1; it != cands.end(); ++it) {
        int sc = score(*it);
        if (sc > bestScore || (sc == bestScore && CompareFileTime(&it->second, &best->second) > 0)) {
            best = it;
            bestScore = sc;
        }
    }
    return best->first;
}

static bool IsOurBuild(const std::wstring& p)
{
    std::vector<unsigned char> b;
    if (!ReadAllBytes(p, b)) return false;
    if (b.size() < 200000) return false;
    static const char needle[] = "HidExtStartWorker";
    const size_t nlen = sizeof(needle) - 1;
    if (b.size() < nlen) return false;
    auto it = std::search(b.begin(), b.end(), needle, needle + nlen);
    return it != b.end();
}

// ---------------------------------------------------------------- 文件信息

struct HidInfo {
    bool exists = false;
    bool ours = false;
    unsigned long long size = 0;
    std::wstring version;
};

// Reads FileVersion from the PE version resource. Works for both our hid.dll
// (1.3.5.0) and an official Riot hid.dll, so the GUI can show what is actually
// sitting in the Game folder instead of just "exists / missing".
static std::wstring ReadFileVersion(const std::wstring& path)
{
    DWORD dummy = 0;
    DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (sz == 0) return L"";
    std::vector<BYTE> buf(sz);
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) return L"";

    auto query = [&](const std::wstring& key) -> std::wstring {
        void* p = nullptr;
        UINT len = 0;
        if (!VerQueryValueW(buf.data(), key.c_str(), &p, &len) || !p || len == 0) return L"";
        const wchar_t* s = (const wchar_t*)p;
        size_t n = 0;
        // For string values VerQueryValueW reports puLen in WCHARs, not bytes.
        size_t cap = len;
        while (n < cap && s[n]) ++n;
        return Trim(std::wstring(s, n));
    };

    struct Lang { WORD lang; WORD cp; };
    Lang* tr = nullptr;
    UINT trLen = 0;
    if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", (LPVOID*)&tr, &trLen) &&
        tr && trLen >= sizeof(Lang)) {
        UINT count = trLen / sizeof(Lang);
        for (UINT i = 0; i < count; ++i) {
            wchar_t key[128]{};
            swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileVersion", tr[i].lang, tr[i].cp);
            std::wstring v = query(key);
            if (!v.empty()) return v;
        }
    }
    const wchar_t* keys[] = {
        L"\\StringFileInfo\\040904b0\\FileVersion",
        L"\\StringFileInfo\\040904e4\\FileVersion",
        L"\\StringFileInfo\\080404b0\\FileVersion",
    };
    for (auto k : keys) {
        std::wstring v = query(k);
        if (!v.empty()) return v;
    }
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT fl = 0;
    if (VerQueryValueW(buf.data(), L"\\", (LPVOID*)&fi, &fl) && fi && fl >= sizeof(VS_FIXEDFILEINFO)) {
        if (fi->dwFileVersionMS || fi->dwFileVersionLS) {
            return Format(L"%u.%u.%u.%u",
                (unsigned)HIWORD(fi->dwFileVersionMS), (unsigned)LOWORD(fi->dwFileVersionMS),
                (unsigned)HIWORD(fi->dwFileVersionLS), (unsigned)LOWORD(fi->dwFileVersionLS));
        }
    }
    return L"";
}

static HidInfo ProbeHid(const std::wstring& path)
{
    HidInfo info;
    WIN32_FILE_ATTRIBUTE_DATA ad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &ad)) return info;
    if (ad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return info;
    info.exists = true;
    info.size = ((unsigned long long)ad.nFileSizeHigh << 32) | ad.nFileSizeLow;
    info.ours = IsOurBuild(path);
    info.version = ReadFileVersion(path);
    return info;
}

static std::wstring HumanSize(unsigned long long n)
{
    if (n >= 1024ull * 1024ull) return Format(L"%.2f MB", (double)n / (1024.0 * 1024.0));
    if (n >= 1024ull) return Format(L"%.1f KB", (double)n / 1024.0);
    return Format(L"%llu B", n);
}

// Windows PE file versions are 4-part (e.g. 1.3.5.0). Show 1.3.5.0 as 1.3.5 so
// the UI matches the release tag style; the value itself always comes from the
// hid.dll file's own version resource, never from this program's version.
static std::wstring DisplayVersion(const std::wstring& v)
{
    if (v.empty()) return v;
    std::wstring s = v;
    while (true) {
        size_t dots = 0;
        for (wchar_t c : s) if (c == L'.') ++dots;
        if (dots < 3) break;
        if (s.size() >= 2 && s.compare(s.size() - 2, 2, L".0") == 0) {
            s.resize(s.size() - 2);
            continue;
        }
        break;
    }
    return s;
}

// Compares dotted numeric versions (up to 4 parts). Empty sorts lowest.
static int CompareVersionStrings(const std::wstring& a, const std::wstring& b)
{
    size_t ia = 0, ib = 0;
    for (int part = 0; part < 4; ++part) {
        long va = 0, vb = 0;
        while (ia < a.size() && iswdigit(a[ia])) { va = va * 10 + (a[ia] - L'0'); ++ia; }
        while (ib < b.size() && iswdigit(b[ib])) { vb = vb * 10 + (b[ib] - L'0'); ++ib; }
        if (va != vb) return va < vb ? -1 : 1;
        if (ia < a.size() && a[ia] == L'.') ++ia;
        if (ib < b.size() && b[ib] == L'.') ++ib;
    }
    return 0;
}

// ---------------------------------------------------------------- 守护

static bool RestoreHid(const std::wstring& dst, const std::wstring& tmp, const std::wstring& backup)
{
    if (FileExists(dst)) return false;
    DeleteFileW(tmp.c_str());
    if (!CopyFileW(backup.c_str(), tmp.c_str(), FALSE)) {
        WriteLog(L"RESTORE-FAIL copy " + std::to_wstring(GetLastError()));
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), dst.c_str(), 0)) {
        DWORD e = GetLastError();
        DeleteFileW(tmp.c_str());
        WriteLog(L"RESTORE-FAIL move " + std::to_wstring(e));
        return false;
    }
    WriteLog(L"RESTORED");
    return true;
}

static void UpdateBackupIfUpgraded(const std::wstring& dst, const std::wstring& backup)
{
    if (!FileExists(dst)) return;
    if (!IsOurBuild(dst)) return;
    if (FilesEqual(dst, backup)) return;
    // Version-agnostic rule: a hid.dll update only needs the new DLL dropped
    // into the Game folder -- the injector never needs to be re-downloaded.
    // Follow any newer our-build hid.dll, but never roll the backup back to an
    // older version (e.g. an old injector that still ships an older DLL).
    if (FileExists(backup) && IsOurBuild(backup)) {
        std::wstring dv = ReadFileVersion(dst);
        std::wstring bv = ReadFileVersion(backup);
        if (!dv.empty() && !bv.empty() && CompareVersionStrings(dv, bv) < 0) {
            WriteLog(L"BACKUP-KEEP newer backup " + bv + L" > game " + dv);
            return;
        }
    }
    if (CopyFileW(dst.c_str(), backup.c_str(), FALSE)) {
        WriteLog(L"BACKUP-UPDATED");
    } else {
        WriteLog(L"BACKUP-UPDATE-FAIL " + std::to_wstring(GetLastError()));
    }
}

static std::wstring PidFilePath(const std::wstring& backup) { return Join(DirName(backup), L"watcher.pid"); }
static std::wstring StopFlagPath(const std::wstring& backup) { return Join(DirName(backup), L"stop.flag"); }

static void WritePidFile(const std::wstring& path)
{
    std::wstring dir = DirName(path);
    if (!dir.empty() && !DirExists(dir)) CreateDirectoryW(dir.c_str(), nullptr);
    WriteAllText(path, std::to_wstring(GetCurrentProcessId()), false);
}

static bool ProcessAlive(DWORD pid)
{
    if (pid == 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok && code == STILL_ACTIVE;
}

static DWORD ReadWatcherPid()
{
    std::wstring pidPath = PidFilePath(g_opt.backup.empty() ? InstalledDll() : g_opt.backup);
    bool ok = false;
    std::wstring t = Trim(ReadTextAuto(pidPath, ok));
    if (!ok || t.empty()) return 0;
    DWORD pid = (DWORD)_wtoi(t.c_str());
    return ProcessAlive(pid) ? pid : 0;
}

static bool ProcessImagePath(DWORD pid, std::wstring& out)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    wchar_t buf[MAX_PATH * 4]{};
    DWORD n = _countof(buf);
    BOOL ok = QueryFullProcessImageNameW(h, 0, buf, &n);
    CloseHandle(h);
    if (ok) out.assign(buf, n);
    return ok != FALSE;
}

// Stops every watcher that belongs to the install dir `root`:
//   1. graceful stop through watcher.pid + stop.flag;
//   2. force-terminate anything still running root\keepalive.exe (covers old
//      persistent builds or a missing/stale pid file).
// Why: a surviving watcher re-creates Game\hid.dll within one poll interval
// (default 250ms) after uninstall deleted it, so the uninstall would think
// the delete failed. It
// also keeps root\keepalive.exe locked, breaking the install copy.
static void StopAllWatchers(const std::wstring& root)
{
    const std::wstring instExe = Join(root, L"keepalive.exe");
    const std::wstring stopFlag = Join(root, L"stop.flag");
    const std::wstring pidFile = Join(root, L"watcher.pid");

    bool ok = false;
    std::wstring t = Trim(ReadTextAuto(pidFile, ok));
    DWORD pid = (ok && !t.empty()) ? (DWORD)_wtoi(t.c_str()) : 0;
    if (pid && ProcessAlive(pid)) {
        WriteAllText(stopFlag, L"stop", false);
        OutLine(L"已请求守护进程退出...");
        for (int i = 0; i < 15; ++i) {
            Sleep(200);
            if (!ProcessAlive(pid)) break;
        }
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID == GetCurrentProcessId()) continue;
                std::wstring img;
                if (!ProcessImagePath(pe.th32ProcessID, img)) continue;
                if (!EqualsNoCase(img, instExe)) continue;
                HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
                if (h) {
                    TerminateProcess(h, 0);
                    WaitForSingleObject(h, 1500);
                    CloseHandle(h);
                    OutLine(L"已结束残留守护进程（PID " + std::to_wstring(pe.th32ProcessID) + L"）");
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    if (pid && ProcessAlive(pid)) {
        OutLine(L"[WARN] 守护进程未退出（PID " + std::to_wstring(pid) + L"），可能被安全软件拦截");
    }
    DeleteFileW(stopFlag.c_str());
    DeleteFileW(pidFile.c_str());
}

static uint64_t NowMs() { return (uint64_t)GetTickCount64(); }

// 只按映像名做只读枚举（Toolhelp 快照）：不打开、不注入、不修改任何游戏进程。
static bool FindProcessByName(const std::wstring& name, DWORD* pidOut)
{
    if (name.empty()) return false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (EqualsNoCase(std::wstring(pe.szExeFile), name)) {
                found = true;
                if (pidOut) *pidOut = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

static int StartWatch()
{
    if (!g_opt.config.empty()) {
        if (!FileExists(g_opt.config)) {
            OutLine(L"[FAIL] 配置文件不存在：" + g_opt.config);
            return 3;
        }
        if (!LoadWatchConfig(g_opt.config)) {
            OutLine(L"[FAIL] 配置文件读取失败：" + g_opt.config);
            return 3;
        }
    }
    if (g_opt.gameDir.empty()) {
        OutLine(L"[FAIL] -Watch 需要 -GameDir 或 -Config");
        return 3;
    }
    if (g_opt.backup.empty()) g_opt.backup = InstalledDll();
    if (!FileExists(g_opt.backup)) {
        WriteLog(L"FATAL backup missing: " + g_opt.backup);
        OutLine(L"[FAIL] 备份不存在：" + g_opt.backup);
        return 3;
    }
    if (!DirExists(g_opt.gameDir)) {
        WriteLog(L"FATAL game dir missing: " + g_opt.gameDir);
        OutLine(L"[FAIL] 游戏目录不存在：" + g_opt.gameDir);
        return 3;
    }

    const std::wstring dst = Join(g_opt.gameDir, L"hid.dll");
    const std::wstring tmp = Join(g_opt.gameDir, L"hid.r3nz.tmp");
    const std::wstring stopFlag = StopFlagPath(g_opt.backup);
    const std::wstring pidPath = PidFilePath(g_opt.backup);
    const std::wstring procName = ProcName();
    const int waitMs = g_opt.gameWaitMs < 0 ? 0 : g_opt.gameWaitMs;
    const uint64_t pollMs = (uint64_t)(g_opt.intervalMs > 0 ? g_opt.intervalMs : 250);
    uint64_t procEvery = pollMs * 4;
    if (procEvery < 200) procEvery = 200;

    WriteLog(L"START gamedir=" + g_opt.gameDir + L" backup=" + g_opt.backup +
        L" interval=" + std::to_wstring(g_opt.intervalMs) + L"ms proc=" + procName +
        L" waitMs=" + (g_opt.persistent ? std::wstring(L"persistent") : std::to_wstring(waitMs)) +
        L" persistent=" + (g_opt.persistent ? L"1" : L"0"));
    WritePidFile(pidPath);
    RestoreHid(dst, tmp, g_opt.backup);
    UpdateBackupIfUpgraded(dst, g_opt.backup);

    uint64_t lastSig = 0;
    const uint64_t t0 = NowMs();
    uint64_t nextProcCheck = 0;
    bool seenGame = false;
    bool loggedFound = false;
    for (;;) {
        if (FileExists(stopFlag)) {
            WriteLog(L"STOP requested by uninstall");
            break;
        }
        if (!FileExists(dst)) {
            RestoreHid(dst, tmp, g_opt.backup);
        } else {
            WIN32_FILE_ATTRIBUTE_DATA ad{};
            uint64_t sig = 0;
            if (GetFileAttributesExW(dst.c_str(), GetFileExInfoStandard, &ad)) {
                sig = ((uint64_t)ad.nFileSizeHigh << 32) | ad.nFileSizeLow;
                sig ^= (((uint64_t)ad.ftLastWriteTime.dwHighDateTime << 32) |
                    ad.ftLastWriteTime.dwLowDateTime);
            }
            if (sig && sig != lastSig) {
                lastSig = sig;
                UpdateBackupIfUpgraded(dst, g_opt.backup);
            }
        }
        const uint64_t now = NowMs();
        if (now >= nextProcCheck) {
            nextProcCheck = now + procEvery;
            DWORD gamePid = 0;
            const bool alive = FindProcessByName(procName, &gamePid);
            if (alive) {
                if (!loggedFound) {
                    WriteLog(Format(L"GAME-FOUND proc=%s pid=%lu", procName.c_str(), (unsigned long)gamePid));
                    loggedFound = true;
                }
                seenGame = true;
            } else if (seenGame) {
                WriteLog(Format(L"GAME-EXIT proc=%s", procName.c_str()));
                break;
            } else if (!g_opt.persistent && now - t0 >= (uint64_t)waitMs) {
                WriteLog(Format(L"NO-GAME-EXIT waited=%llums proc=%s",
                    (unsigned long long)(now - t0), procName.c_str()));
                break;
            }
        }
        Sleep((DWORD)pollMs);
    }
    DeleteFileW(pidPath.c_str());
    return 0;
}

// ---------------------------------------------------------------- 子进程

static std::wstring QuoteArg(const std::wstring& a)
{
    if (a.empty()) return L"\"\"";
    std::wstring r = L"\"";
    for (size_t i = 0; i < a.size(); ++i) {
        size_t bs = 0;
        while (i < a.size() && a[i] == L'\\') { ++bs; ++i; }
        if (i == a.size()) {
            r.append(bs * 2 + 1, L'\\');
            break;
        }
        if (a[i] == L'"') {
            r.append(bs * 2 + 1, L'\\');
            r += L'"';
        } else {
            r.append(bs, L'\\');
            r += a[i];
        }
    }
    r += L'"';
    return r;
}

static bool RunChild(const std::vector<std::wstring>& args, DWORD& exitCode, std::wstring* outText = nullptr)
{
    std::wstring cmd = QuoteArg(g_selfPath);
    for (auto& a : args) cmd += L" " + QuoteArg(a);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    // Capture child stdout/stderr into %TEMP%\r3nz_injector_last.log so the GUI
    // can show the real failure reason (previously the console output was
    // hidden and the GUI only saw an exit code).
    HANDLE hOut = INVALID_HANDLE_VALUE;
    HANDLE hNul = INVALID_HANDLE_VALUE;
    std::wstring outPath;
    if (outText) {
        std::wstring cands[2];
        wchar_t tmp[MAX_PATH * 2]{};
        DWORD n = GetTempPathW(_countof(tmp), tmp);
        if (n > 0 && n < _countof(tmp)) cands[0] = Join(std::wstring(tmp), L"r3nz_injector_last.log");
        cands[1] = Join(g_selfDir, L"r3nz_injector_last.log");
        SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
        for (int i = 0; i < 2 && hOut == INVALID_HANDLE_VALUE; ++i) {
            if (cands[i].empty()) continue;
            hOut = CreateFileW(cands[i].c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hOut != INVALID_HANDLE_VALUE) outPath = cands[i];
        }
        if (hOut != INVALID_HANDLE_VALUE) {
            hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            si.dwFlags |= STARTF_USESTDHANDLES;
            si.hStdOutput = hOut;
            si.hStdError = hOut;
            si.hStdInput = (hNul != INVALID_HANDLE_VALUE) ? hNul : nullptr;
        }
    }

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    BOOL spawned = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, outText ? TRUE : FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (hOut != INVALID_HANDLE_VALUE) CloseHandle(hOut);
    if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
    if (!spawned) {
        exitCode = GetLastError();
        if (outText) *outText = Format(L"[FAIL] 无法启动子进程（错误 %lu）", (unsigned long)exitCode);
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    exitCode = code;
    if (outText && !outPath.empty()) {
        bool ok = false;
        std::wstring t = ReadTextAuto(outPath, ok);
        if (ok) *outText = t;
    }
    return true;
}

static DWORD SpawnWatcher(const std::wstring& exePath)
{
    std::wstring cmd = QuoteArg(exePath) + L" -Watch -GameDir " + QuoteArg(g_opt.gameDir) +
        L" -Backup " + QuoteArg(InstalledDll()) + L" -Log " + QuoteArg(InstalledLog()) +
        L" -ProcName " + QuoteArg(ProcName()) +
        L" -GameWaitMs " + std::to_wstring(g_opt.gameWaitMs) +
        L" -IntervalMs " + std::to_wstring(g_opt.intervalMs);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    if (!CreateProcessW(exePath.c_str(), buf.data(), nullptr, nullptr, FALSE,
        0, nullptr, nullptr, &si, &pi)) {
        return 0;
    }
    DWORD pid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return pid;
}

// ---------------------------------------------------------------- CLI 命令

static int CmdStatus()
{
    std::wstring gd = FindGameDir();
    OutLine(L"安装目录 ：" + TargetRoot());
    HidInfo bak = ProbeHid(InstalledDll());
    OutLine(L"备份文件 ：" + InstalledDll() + (bak.exists
        ? L"  [存在" + (bak.version.empty() ? L"" : L" 版本 " + DisplayVersion(bak.version)) + L"]"
        : L"  [缺失]"));
    OutLine(L"登录自启 ：" + StartupCmd() +
        (FileExists(StartupCmd()) ? L"  [已启用（显式安装）]" : L"  [未启用（默认）]"));
    if (FileExists(LegacyStartupCmd())) OutLine(L"旧版启动项 ：发现旧名称启动项（安装/卸载会清理）：" + LegacyStartupCmd());
    DWORD pid = ReadWatcherPid();
    if (pid) OutLine(L"守护进程 ：运行中（PID " + std::to_wstring(pid) + L"）");
    else OutLine(L"守护进程 ：未运行");
    if (!gd.empty()) {
        std::wstring d = Join(gd, L"hid.dll");
        HidInfo hi = ProbeHid(d);
        if (hi.exists) {
            OutLine(L"游戏目录 ：" + d + L"  [存在 " + std::to_wstring(hi.size) + L" 字节 / " +
                (hi.version.empty() ? L"版本未知" : L"版本 " + DisplayVersion(hi.version)) + L" / " +
                (hi.ours ? L"我们的构建" : L"非我们的文件") + L"]");
        } else {
            OutLine(L"游戏目录 ：" + d + L"  [缺失]");
        }
    } else {
        OutLine(L"游戏目录 ：未找到（用 -GameDir 指定）");
    }
    return 0;
}

static int CmdInstall()
{
    const std::wstring srcDll = Join(g_selfDir, L"hid.dll");
    if (!FileExists(srcDll)) {
        OutLine(L"[FAIL] 同目录下没有 hid.dll：" + srcDll);
        OutLine(L"       请把 hid.dll 与 " + FileName(g_selfPath) + L" 放在同一个文件夹里。");
        return 1;
    }
    std::wstring gd = FindGameDir();
    if (gd.empty() || !DirExists(gd)) {
        OutLine(L"[FAIL] 没找到 League of Legends.exe，请指定游戏目录，例如：");
        OutLine(L"       " + FileName(g_selfPath) + L" -Install -GameDir \"D:\\Game\\weGameApps\\英雄联盟\\Game\"");
        return 3;
    }
    g_opt.gameDir = gd;
    OutLine(L"游戏目录：" + g_opt.gameDir);

    std::wstring root = TargetRoot();
    const std::wstring dst = Join(g_opt.gameDir, L"hid.dll");

    // Stop any previous watcher first: it may hold root\keepalive.exe or
    // re-create Game\hid.dll while we copy files.
    StopAllWatchers(root);

    // 版本无关：hid.dll 更新时只把新 DLL 放进游戏目录即可，注入程序无需重新下载。
    // 备份来源在「游戏目录现有 hid.dll / 已有备份 / 同目录随包 hid.dll」里取版本最高者
    // （版本相同优先取游戏目录，即用户刚替换的新构建）。这样旧注入程序不会把新
    // hid.dll 降级；游戏目录缺文件时也会用版本最高的那份补回。
    struct BackupCand {
        std::wstring path;
        std::wstring ver;
        bool fromGame;
        bool exists;
        bool ours;
        const wchar_t* label;
    };
    auto makeCand = [](const std::wstring& p, bool fromGame, const wchar_t* label) {
        HidInfo hi = ProbeHid(p);
        BackupCand c{ p, hi.version, fromGame, hi.exists, hi.ours, label };
        return c;
    };
    BackupCand cGame = makeCand(dst, true, L"游戏目录");
    BackupCand cBak = makeCand(Join(root, L"hid.dll"), false, L"已有备份");
    BackupCand cSrc = makeCand(srcDll, false, L"随包 hid.dll");
    BackupCand* pick = nullptr;
    auto consider = [&](BackupCand& c) {
        if (!c.exists || !c.ours) return;
        if (!pick) { pick = &c; return; }
        int cmp = CompareVersionStrings(c.ver, pick->ver);
        if (cmp > 0 || (cmp == 0 && c.fromGame && !pick->fromGame)) pick = &c;
    };
    consider(cGame);
    consider(cBak);
    consider(cSrc);
    if (!pick) { OutLine(L"[FAIL] 同目录下的 hid.dll 不可用：" + srcDll); return 1; }
    std::wstring backupSrc = pick->path;
    std::wstring backupVer = pick->ver;
    std::wstring backupFrom = pick->label;

    // Create the install dir and write the hid.dll backup. If %LOCALAPPDATA%
    // cannot be written (e.g. security software blocks it), fall back to
    // R3nzSkinData next to the exe; TargetRoot() then resolves to that folder
    // for the GUI/CLI as well.
    auto prepareRoot = [&](const std::wstring& r, std::wstring& exeOut, std::wstring& dllOut) -> DWORD {
        exeOut = Join(r, L"keepalive.exe");
        dllOut = Join(r, L"hid.dll");
        if (!DirExists(r)) {
            if (!CreateDirectoryW(r.c_str(), nullptr) && !DirExists(r)) return GetLastError();
        }
        if (!EqualsNoCase(backupSrc, dllOut)) {
            if (!CopyFileW(backupSrc.c_str(), dllOut.c_str(), FALSE)) return GetLastError();
        }
        return 0;
    };
    std::wstring instExe, instDll;
    DWORD rootErr = prepareRoot(root, instExe, instDll);
    if (rootErr != 0) {
        std::wstring alt = Join(g_selfDir, L"R3nzSkinData");
        DWORD altErr = 1;
        std::wstring altExe, altDll;
        if (!EqualsNoCase(alt, root)) altErr = prepareRoot(alt, altExe, altDll);
        if (altErr == 0) {
            OutLine(Format(L"[WARN] 默认安装目录不可写（错误 %lu），改用程序目录：%s",
                (unsigned long)rootErr, alt.c_str()));
            if (DirExists(root)) RemoveDirectoryW(root.c_str());   // only removes an empty dir
            root = alt;
            instExe = altExe;
            instDll = altDll;
        } else {
            OutLine(Format(L"[FAIL] 写入安装目录失败（错误 %lu：%s）：%s", (unsigned long)rootErr,
                rootErr == ERROR_ACCESS_DENIED ? L"拒绝访问，可能被安全软件拦截" : L"请检查权限与磁盘空间",
                root.c_str()));
            OutLine(L"       可将本程序与 hid.dll 所在文件夹加入杀毒软件白名单后重试。");
            return 6;
        }
    }
    g_opt.targetRoot = root;   // make InstalledDll()/InstalledLog() resolve to the chosen root

    std::wstring watchExe = instExe;
    if (!EqualsNoCase(g_selfPath, instExe)) {
        if (!CopyFileW(g_selfPath.c_str(), instExe.c_str(), FALSE)) {
            DWORD e = GetLastError();
            if (FileExists(instExe)) {
                OutLine(Format(L"[WARN] 更新安装副本失败（错误 %lu），继续使用已有副本", (unsigned long)e));
            } else {
                OutLine(Format(L"[WARN] 写入安装副本失败（错误 %lu），守护将直接从程序目录运行", (unsigned long)e));
                watchExe = g_selfPath;
            }
        }
    }
    OutLine(L"已备份到：" + root + (backupVer.empty() ? L"" : L"（hid.dll " + DisplayVersion(backupVer) + L"，来源：" + backupFrom + L"）"));

    const std::wstring cfgPath = Join(root, L"watch.json");
    if (!WriteWatchConfig(cfgPath)) {
        DWORD e = GetLastError();
        OutLine(Format(L"[FAIL] 写入配置失败（错误 %lu）：%s", (unsigned long)e, cfgPath.c_str()));
        return 9;
    }

    // R2：默认不写任何登录自启；只有显式 -InstallStartup 才写，且用中性文件名。
    if (g_opt.installStartup) {
        bool sameRoot = false;
        std::wstring defRoot = Join(LocalAppData(), L"R3nzSkin");
        sameRoot = EqualsNoCase(
            std::wstring(root).append(root.empty() || root.back() != L'\\' ? L"\\" : L"").c_str(),
            std::wstring(defRoot).append(defRoot.empty() || defRoot.back() != L'\\' ? L"\\" : L"").c_str());
        std::wstring exeRef, cfgRef;
        if (sameRoot) {
            exeRef = L"%LOCALAPPDATA%\\R3nzSkin\\keepalive.exe";
            cfgRef = L"%LOCALAPPDATA%\\R3nzSkin\\watch.json";
        } else {
            exeRef = instExe;
            cfgRef = cfgPath;
        }
        bool ascii = true;
        for (wchar_t c : exeRef) if (c > 127) ascii = false;
        for (wchar_t c : cfgRef) if (c > 127) ascii = false;
        if (ascii) {
            std::wstring line = L"@echo off\r\n"
                L"rem HidKeepAlive - generated by keepalive.exe -InstallStartup\r\n"
                L"rem delete this .cmd to disable autostart\r\n"
                L"start \"\" /min \"" + exeRef + L"\" -Watch -Config \"" + cfgRef + L"\" -Persistent\r\n";
            WriteAllText(StartupCmd(), line, false);
            OutLine(L"已添加登录自启（显式选择，中性文件名）：" + StartupCmd());
        } else {
            OutLine(L"[WARN] 安装目录路径含非 ASCII 字符，未写登录自启（可手动创建快捷方式）");
        }
    } else {
        OutLine(L"登录自启：未写入（默认不写；如需登录后自动守护请加 -InstallStartup）");
    }
    // 旧版本默认写下的品牌名启动项：升级安装时清理，不再保留品牌痕迹。
    if (FileExists(LegacyStartupCmd())) {
        if (DeleteFileW(LegacyStartupCmd().c_str())) OutLine(L"已清理旧版品牌名启动项：" + LegacyStartupCmd());
        else OutLine(L"[WARN] 旧版启动项清理失败：" + LegacyStartupCmd());
    }

    bool deployOk = true;
    if (!FileExists(dst)) {
        const std::wstring tmpDeploy = Join(g_opt.gameDir, L"hid.r3nz.install.tmp");
        auto copyRetry = [](const std::wstring& src, const std::wstring& to, DWORD& errOut) -> bool {
            for (int i = 0; i < 6; ++i) {
                if (CopyFileW(src.c_str(), to.c_str(), FALSE)) { errOut = 0; return true; }
                errOut = GetLastError();
                if (errOut != ERROR_SHARING_VIOLATION && errOut != ERROR_ACCESS_DENIED &&
                    errOut != ERROR_LOCK_VIOLATION) break;
                Sleep(150);
            }
            return false;
        };
        DWORD ce = 0;
        bool ok = false;
        for (int attempt = 0; attempt < 4 && !ok; ++attempt) {
            DWORD te = 0;
            if (copyRetry(instDll, tmpDeploy, te)) {
                if (MoveFileExW(tmpDeploy.c_str(), dst.c_str(), 0)) { ok = true; break; }
                ce = GetLastError();
                DeleteFileW(tmpDeploy.c_str());
                Sleep(150);
            } else {
                ce = te;
            }
        }
        if (!ok && !FileExists(dst)) {
            // 安全软件有时会拦截「临时文件 + 改名」或刚写入的备份文件：
            // 退化为直接写入，先试备份副本，再试随包 hid.dll。
            if (copyRetry(instDll, dst, ce)) ok = true;
            else if (copyRetry(srcDll, dst, ce)) ok = true;
        }
        if (!ok && !FileExists(dst)) {
            // 最后手段：通过系统自带 cmd.exe 复制（部分安全软件只拦截本进程写盘）。
            std::wstring cmd = L"cmd.exe /d /c copy /y \"" + instDll + L"\" \"" + dst + L"\"";
            STARTUPINFOW si2{};
            si2.cb = sizeof(si2);
            si2.dwFlags = STARTF_USESHOWWINDOW;
            si2.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi2{};
            std::vector<wchar_t> cb(cmd.begin(), cmd.end());
            cb.push_back(0);
            if (CreateProcessW(nullptr, cb.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                nullptr, nullptr, &si2, &pi2)) {
                WaitForSingleObject(pi2.hProcess, 10000);
                CloseHandle(pi2.hThread);
                CloseHandle(pi2.hProcess);
            }
            if (FileExists(dst)) ok = true;
        }
        if (!ok || !FileExists(dst)) {
            DeleteFileW(tmpDeploy.c_str());
            if (ce == 0) ce = ERROR_ACCESS_DENIED;
            OutLine(Format(L"[FAIL] 写入游戏目录 hid.dll 失败（错误 %lu：%s）：%s", (unsigned long)ce,
                ce == ERROR_ACCESS_DENIED ? L"拒绝访问，可能被占用、安全软件或目录权限拦截" : L"写入失败",
                dst.c_str()));
            OutLine(L"       请关闭游戏后重试；仍失败请把本程序文件夹复制到桌面等普通目录再运行（不要在项目/构建目录内运行），");
            OutLine(L"       或右键以管理员身份运行。");
            deployOk = false;
        } else {
            OutLine(L"已放回：" + dst);
        }
    } else {
        OutLine(L"目标已存在，不覆盖：" + dst);
    }
    if (!deployOk) return 10;

    if (!g_opt.noLaunch) {
        DeleteFileW(StopFlagPath(instDll).c_str());
        DWORD pid = SpawnWatcher(watchExe);
        if (pid) {
            OutLine(L"守护已在后台启动（PID " + std::to_wstring(pid) + L"），等待游戏运行；游戏退出后自动结束。");
        } else {
            DWORD e = GetLastError();
            OutLine(Format(L"[FAIL] 后台守护启动失败（错误 %lu）：%s", (unsigned long)e, watchExe.c_str()));
            return 11;
        }
    }

    OutLine(L"");
    OutLine(L"完成。守护只在游戏运行期间补回被删的 hid.dll（约 0.25 秒内）；游戏退出后自动结束。");
    OutLine(L"查看状态：" + FileName(g_selfPath) + L" -Status");
    if (g_opt.installStartup) OutLine(L"取消自启：" + FileName(g_selfPath) + L" -Uninstall，或删除 " + StartupCmd());
    else OutLine(L"登录自启：未启用（默认不写）");
    OutLine(L"彻底卸载：" + FileName(g_selfPath) + L" -Uninstall");
    return 0;
}

static int CmdUninstall()
{
    const std::wstring root = TargetRoot();
    int rc = 0;

    // Resolve the game folder BEFORE the install dir (watch.json) is removed.
    std::wstring gd = g_opt.gameDir;
    if (gd.empty() || !DirExists(gd)) gd = ConfigGameDir();
    if (gd.empty() || !DirExists(gd)) gd = FindGameDir();
    const std::wstring bakPath = InstalledDll();

    // 停掉守护（含旧版常驻进程/丢失 pid 文件的残留进程），否则它会在删除后
    // 下一个轮询周期（默认 250ms）内把 hid.dll 补回，让卸载误判为「删除失败」。
    StopAllWatchers(root);

    // 清理中性名启动项与旧版品牌名启动项（卸载要删净）。
    const std::wstring startupFiles[2] = { StartupCmd(), LegacyStartupCmd() };
    for (const auto& sc : startupFiles) {
        if (FileExists(sc)) {
            if (DeleteFileW(sc.c_str())) OutLine(L"已删除登录自启：" + sc);
            else OutLine(L"[WARN] 启动项删除失败：" + sc);
        }
    }

    // Remove the hid.dll this program deployed into the Game folder, but ONLY
    // when it is really ours -- never delete an official Riot DLL or a foreign
    // file the user put there. Leftover .tmp files from our atomic writes are
    // also cleaned.
    if (!gd.empty()) {
        const std::wstring dst = Join(gd, L"hid.dll");
        HidInfo hi = ProbeHid(dst);
        if (hi.exists) {
            bool ours = hi.ours || (FileExists(bakPath) && FilesEqual(dst, bakPath));
            if (ours) {
                DWORD lastErr = 0;
                for (int attempt = 0; attempt < 5 && FileExists(dst); ++attempt) {
                    DWORD attrs = GetFileAttributesW(dst.c_str());
                    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY))
                        SetFileAttributesW(dst.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
                    if (DeleteFileW(dst.c_str())) break;
                    lastErr = GetLastError();
                    Sleep(120);
                }
                if (FileExists(dst)) {
                    OutLine(Format(L"[WARN] 游戏目录 hid.dll 删除失败（错误 %lu：%s）：%s",
                        (unsigned long)lastErr,
                        lastErr == ERROR_ACCESS_DENIED ? L"拒绝访问，可能被占用或被安全软件拦截" : L"文件可能正被占用",
                        dst.c_str()));
                    rc = 4;
                } else {
                    OutLine(L"已删除游戏目录 hid.dll：" + dst);
                }
            } else {
                OutLine(L"游戏目录 hid.dll 不是本程序的版本，未删除：" + dst);
            }
        } else {
            OutLine(L"游戏目录没有 hid.dll：" + dst);
        }
        DeleteFileW(Join(gd, L"hid.r3nz.tmp").c_str());
        DeleteFileW(Join(gd, L"hid.r3nz.install.tmp").c_str());
    } else {
        OutLine(L"未找到游戏目录，跳过游戏目录 hid.dll 清理（可用 -GameDir 指定）");
    }

    if (DirExists(root)) {
        bool ok = false;
        for (int i = 0; i < 15 && !ok; ++i) {
            // 递归删除目录内容
            std::vector<std::wstring> files, dirs;
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(Join(root, L"*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) dirs.push_back(Join(root, fd.cFileName));
                    else files.push_back(Join(root, fd.cFileName));
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            for (auto& f : files) DeleteFileW(f.c_str());
            for (auto& d : dirs) {
                // 安装目录只有一层文件；子目录（若用户放入）逐个清空
                WIN32_FIND_DATAW sd{};
                HANDLE sh = FindFirstFileW(Join(d, L"*").c_str(), &sd);
                if (sh != INVALID_HANDLE_VALUE) {
                    do {
                        if (wcscmp(sd.cFileName, L".") == 0 || wcscmp(sd.cFileName, L"..") == 0) continue;
                        DeleteFileW(Join(d, sd.cFileName).c_str());
                    } while (FindNextFileW(sh, &sd));
                    FindClose(sh);
                }
                RemoveDirectoryW(d.c_str());
            }
            RemoveDirectoryW(root.c_str());
            ok = !DirExists(root);
            if (!ok) Sleep(400);
        }
        if (ok) {
            OutLine(L"已删除安装目录：" + root);
        } else {
            OutLine(L"[WARN] 安装目录未完全删除：" + root);
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(Join(root, L"*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    OutLine(std::wstring(L"       残留：") + fd.cFileName);
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            OutLine(L"       通常是被安全软件扫描占用，过几秒再运行一次 -Uninstall 即可。");
            if (rc == 0) rc = 5;
        }
    }
    // 若之前用过程序目录回退安装（R3nzSkinData），或 %LOCALAPPDATA% 下留有
    // 空的默认目录，卸载时一并清掉空目录，避免界面把残留空目录判成未卸载。
    const std::wstring altRoot = Join(g_selfDir, L"R3nzSkinData");
    const std::wstring defRoot = Join(LocalAppData(), L"R3nzSkin");
    if (!EqualsNoCase(root, altRoot) && DirExists(altRoot)) RemoveDirectoryW(altRoot.c_str());
    if (!EqualsNoCase(root, defRoot) && DirExists(defRoot)) RemoveDirectoryW(defRoot.c_str());
    OutLine(L"");
    if (rc == 0) OutLine(L"卸载完成。游戏目录中由本程序放入的 hid.dll 已一并删除。");
    else OutLine(L"卸载未完全成功，请查看上面的提示。");
    return rc;
}

// ---------------------------------------------------------------- GUI（Win32 + GDI）

namespace gui {

struct Rect { int l, t, r, b; };
static bool InRect(const RECT& r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

enum Btn { BTN_NONE = -1, BTN_INSTALL = 0, BTN_REFRESH, BTN_UNINSTALL, BTN_BROWSE, BTN_COUNT };
enum Kind { K_MUTED = 0, K_TEXT, K_OK, K_WARN, K_DANGER };

#define IDI_APP 101

struct UiState {
    HWND hwnd = nullptr;
    HWND hEdit = nullptr;
    HFONT fTitle = nullptr, fUi = nullptr, fBold = nullptr, fSmall = nullptr, fTiny = nullptr;
    HBRUSH brWhite = nullptr;
    HICON hIconBig = nullptr;
    int dpi = 96;
    int hover = BTN_NONE;
    int pressed = BTN_NONE;
    bool busy = false;
    bool tracking = false;

    RECT rcEdit{}, rcBrowse{}, rcInstall{}, rcRefresh{}, rcUninstall{};

    // 状态卡片内容（4 行：游戏目录 / hid.dll / 后台守护 / 备份文件）
    std::wstring dirVal, dllVal, procVal, autoVal, bakVal;
    int dirKind = K_MUTED, dllKind = K_MUTED, procKind = K_MUTED, autoKind = K_MUTED, bakKind = K_MUTED;
    std::wstring badge = L"未安装";
    int badgeKind = K_MUTED;
    std::wstring msg = L"准备就绪。";
    int msgKind = K_MUTED;
    bool autoFound = false;
};

static UiState ui;

static int S(int v) { return MulDiv(v, ui.dpi, 96); }

static COLORREF Col(Kind k)
{
    switch (k) {
    case K_TEXT: return RGB(15, 23, 42);
    case K_OK: return RGB(21, 128, 61);
    case K_WARN: return RGB(180, 83, 9);
    case K_DANGER: return RGB(220, 38, 38);
    default: return RGB(100, 116, 139);
    }
}

static void FillRound(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border /* 0xFFFFFFFF = none */)
{
    int saved = SaveDC(dc);
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = border == 0x00FFFFFF ? (HPEN)GetStockObject(NULL_PEN) : CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldB = SelectObject(dc, br);
    HGDIOBJ oldP = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
    SelectObject(dc, oldB);
    SelectObject(dc, oldP);
    DeleteObject(br);
    if (border != 0x00FFFFFF) DeleteObject(pen);
    RestoreDC(dc, saved);
}

static void DrawTextIn(HDC dc, const std::wstring& s, RECT r, HFONT f, COLORREF col, UINT flags,
    int rightPad = 0, int leftPad = 0)
{
    r.left += leftPad;
    r.right -= rightPad;
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, flags | DT_NOPREFIX);
    SelectObject(dc, old);
}

static void UpdateStatus(bool probe)
{
    wchar_t buf[1024]{};
    std::wstring gd;
    if (ui.hEdit) {
        int n = GetWindowTextW(ui.hEdit, buf, _countof(buf));
        gd = n > 0 ? Trim(buf) : L"";
    }
    if (gd.empty() && probe) {
        // 1) game dir recorded by the last install; 2) auto-detect that
        // prefers the install already carrying our hid.dll (multi-install fix).
        gd = ConfigGameDir();
        if (gd.empty()) gd = FindGameDir();
        if (!gd.empty() && ui.hEdit) {
            SetWindowTextW(ui.hEdit, gd.c_str());
            ui.autoFound = true;
        }
    }

    bool dirExists = !gd.empty() && DirExists(gd);
    bool dirHasExe = dirExists && FileExists(Join(gd, L"League of Legends.exe"));
    HidInfo gameDll;
    if (dirExists) gameDll = ProbeHid(Join(gd, L"hid.dll"));

    if (gd.empty()) {
        ui.dirVal = L"未选择目录";
        ui.dirKind = K_WARN;
    } else if (!dirExists) {
        ui.dirVal = L"目录不存在";
        ui.dirKind = K_DANGER;
    } else if (!dirHasExe) {
        ui.dirVal = L"无效（缺少 League of Legends.exe）";
        ui.dirKind = K_WARN;
    } else {
        ui.dirVal = L"有效（已找到 League of Legends.exe）";
        ui.dirKind = K_OK;
    }

    if (gameDll.exists) {
        std::wstring ver = gameDll.version.empty() ? L"版本未知" : L"版本 " + DisplayVersion(gameDll.version);
        if (gameDll.ours) {
            ui.dllVal = ver + L" · 已部署 · " + HumanSize(gameDll.size);
            ui.dllKind = K_OK;
        } else {
            ui.dllVal = ver + L" · 非本程序文件";
            ui.dllKind = K_WARN;
        }
    } else if (!dirHasExe) {
        ui.dllVal = L"—";
        ui.dllKind = K_MUTED;
    } else {
        ui.dllVal = L"缺失（点「安装」放入）";
        ui.dllKind = K_WARN;
    }

    DWORD pid = ReadWatcherPid();
    if (pid) {
        ui.procVal = Format(L"运行中 · PID %lu", (unsigned long)pid);
        ui.procKind = K_OK;
    } else {
        ui.procVal = L"未运行";
        ui.procKind = gameDll.ours ? K_WARN : K_MUTED;
    }

    if (FileExists(StartupCmd())) { ui.autoVal = L"已启用（显式安装 · HidKeepAlive.cmd）"; ui.autoKind = K_OK; }
    else if (FileExists(LegacyStartupCmd())) { ui.autoVal = L"旧版品牌启动项（重装/卸载会清理）"; ui.autoKind = K_WARN; }
    else { ui.autoVal = L"未启用（默认）"; ui.autoKind = K_MUTED; }

    HidInfo bak = ProbeHid(InstalledDll());
    if (bak.exists) {
        std::wstring ver = bak.version.empty() ? L"版本未知" : L"版本 " + DisplayVersion(bak.version);
        ui.bakVal = ver + L" · " + HumanSize(bak.size);
        ui.bakKind = K_TEXT;
        if (gameDll.exists && gameDll.ours && bak.ours &&
            !gameDll.version.empty() && !bak.version.empty() &&
            CompareVersionStrings(gameDll.version, bak.version) != 0) {
            ui.bakVal += L" · 与游戏目录不一致";
            ui.bakKind = K_WARN;
        }
    } else {
        ui.bakVal = L"缺失（尚未安装）";
        ui.bakKind = K_MUTED;
    }

    if (pid) {
        ui.badge = L"守护运行中";
        ui.badgeKind = K_OK;
    } else if (gameDll.ours) {
        ui.badge = L"已部署 · 未守护";
        ui.badgeKind = K_WARN;
    } else {
        ui.badge = L"未安装";
        ui.badgeKind = K_MUTED;
    }
}

static void SetMsg(const std::wstring& s, Kind k)
{
    ui.msg = s;
    ui.msgKind = k;
    if (ui.hwnd) {
        InvalidateRect(ui.hwnd, nullptr, FALSE);
        UpdateWindow(ui.hwnd);
    }
}

static void SetBusy(bool b)
{
    ui.busy = b;
    if (ui.hwnd) {
        HCURSOR c = LoadCursor(nullptr, b ? IDC_WAIT : IDC_ARROW);
        SetCursor(c);
        InvalidateRect(ui.hwnd, nullptr, FALSE);
        UpdateWindow(ui.hwnd);
    }
}

static void Layout()
{
    int dpiX = 96;
    HDC dc = GetDC(ui.hwnd);
    if (dc) { dpiX = GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(ui.hwnd, dc); }
    ui.dpi = dpiX;
    ui.rcEdit = { S(28), S(154), S(492), S(190) };
    ui.rcBrowse = { S(502), S(154), S(612), S(190) };
    ui.rcInstall = { S(28), S(436), S(252), S(480) };
    ui.rcRefresh = { S(264), S(436), S(424), S(480) };
    ui.rcUninstall = { S(436), S(436), S(612), S(480) };
}

static void CreateFonts()
{
    int hTitle = -MulDiv(25, ui.dpi, 96);
    int hUi = -MulDiv(13, ui.dpi, 96);
    int hSmall = -MulDiv(12, ui.dpi, 96);
    int hTiny = -MulDiv(11, ui.dpi, 96);
    const wchar_t* fam = L"Microsoft YaHei UI";
    ui.fTitle = CreateFontW(hTitle, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, fam);
    ui.fUi = CreateFontW(hUi, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, fam);
    ui.fBold = CreateFontW(hUi, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, fam);
    ui.fSmall = CreateFontW(hSmall, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, fam);
    ui.fTiny = CreateFontW(hTiny, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, fam);
}

static int HitButton(int x, int y)
{
    if (InRect(ui.rcInstall, x, y)) return BTN_INSTALL;
    if (InRect(ui.rcRefresh, x, y)) return BTN_REFRESH;
    if (InRect(ui.rcUninstall, x, y)) return BTN_UNINSTALL;
    if (InRect(ui.rcBrowse, x, y)) return BTN_BROWSE;
    return BTN_NONE;
}

static void DrawButton(HDC dc, const std::wstring& text, const RECT& r, int id, int kind);

static void DrawDot(HDC dc, int cx, int cy, int r, COLORREF col)
{
    HBRUSH br = CreateSolidBrush(col);
    HPEN pen = CreatePen(PS_SOLID, 1, col);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    Ellipse(dc, cx - r, cy - r, cx + r, cy + r);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

static void Paint(HDC target)
{
    RECT cr;
    GetClientRect(ui.hwnd, &cr);
    HBRUSH bg = CreateSolidBrush(RGB(244, 246, 251));
    FillRect(target, &cr, bg);
    DeleteObject(bg);

    // ---- 顶部深色标题栏（与程序图标同色系：深海军蓝 + 亮蓝细线）----
    const int headerH = S(112);
    const int bands = 28;
    for (int i = 0; i < bands; ++i) {
        int y0 = headerH * i / bands;
        int y1 = headerH * (i + 1) / bands;
        int t = i * 100 / (bands - 1);
        int r = 10 + (24 - 10) * t / 100;
        int g = 19 + (42 - 19) * t / 100;
        int b = 36 + (78 - 36) * t / 100;
        HBRUSH band = CreateSolidBrush(RGB(r, g, b));
        RECT rr = { 0, y0, cr.right, y1 + 1 };
        FillRect(target, &rr, band);
        DeleteObject(band);
    }
    RECT accent = { 0, S(110), cr.right, S(112) };
    HBRUSH acc = CreateSolidBrush(RGB(37, 99, 235));
    FillRect(target, &accent, acc);
    DeleteObject(acc);

    // 图标
    if (ui.hIconBig) {
        DrawIconEx(target, S(26), S(23), ui.hIconBig, S(64), S(64), 0, nullptr, DI_NORMAL);
    }

    // 标题 / 副标题
    RECT rt = { S(106), S(20), S(470), S(58) };
    DrawTextIn(target, L"R3nzSkin 注入程序", rt, ui.fTitle, RGB(255, 255, 255),
        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT rs = { S(108), S(60), S(470), S(84) };
    DrawTextIn(target, L"英雄联盟换肤 · 按需守护 hid.dll · 版本读取自 hid.dll", rs, ui.fTiny, RGB(158, 176, 204),
        DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // 状态徽标
    RECT rb = { S(480), S(28), S(612), S(58) };
    COLORREF badgeBg, badgeFg;
    if (ui.badgeKind == K_OK) {
        badgeBg = RGB(20, 83, 57); badgeFg = RGB(209, 250, 229);
    } else if (ui.badgeKind == K_WARN) {
        badgeBg = RGB(124, 45, 18); badgeFg = RGB(254, 215, 170);
    } else {
        badgeBg = RGB(51, 65, 85); badgeFg = RGB(226, 232, 240);
    }
    FillRound(target, rb, S(15), badgeBg, 0x00FFFFFF);
    DrawTextIn(target, ui.badge, rb, ui.fBold, badgeFg, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // ---- 游戏目录 ----
    RECT rl = { S(28), S(128), S(300), S(150) };
    DrawTextIn(target, L"游戏目录", rl, ui.fSmall, RGB(100, 116, 139),
        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    FillRound(target, ui.rcEdit, S(6), RGB(255, 255, 255), RGB(203, 213, 225));
    DrawButton(target, L"浏览…", ui.rcBrowse, BTN_BROWSE, 0);

    // ---- 状态卡片（4 行：游戏目录 / hid.dll / 后台守护 / 备份文件）----
    RECT cardShadow = { S(28), S(209), S(612), S(373) };
    FillRound(target, cardShadow, S(10), RGB(226, 232, 240), 0x00FFFFFF);
    RECT card = { S(28), S(206), S(612), S(370) };
    FillRound(target, card, S(10), RGB(255, 255, 255), RGB(226, 232, 240));

    const wchar_t* labels[4] = { L"游戏目录", L"hid.dll", L"后台守护", L"备份文件" };
    std::wstring vals[4] = { ui.dirVal, ui.dllVal, ui.procVal, ui.bakVal };
    int kinds[4] = { ui.dirKind, ui.dllKind, ui.procKind, ui.bakKind };
    for (int i = 0; i < 4; ++i) {
        int cy = S(216 + i * 36 + 18);
        if (i > 0) {
            RECT dv = { S(48), S(216 + i * 36), S(592), S(216 + i * 36) + 1 };
            HBRUSH db = CreateSolidBrush(RGB(241, 245, 249));
            FillRect(target, &dv, db);
            DeleteObject(db);
        }
        DrawDot(target, S(48), cy, S(4), Col((Kind)kinds[i]));
        RECT rk = { S(64), cy - S(12), S(160), cy + S(12) };
        DrawTextIn(target, labels[i], rk, ui.fSmall, RGB(100, 116, 139),
            DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT rv = { S(168), cy - S(12), S(594), cy + S(12) };
        DrawTextIn(target, vals[i], rv, ui.fSmall, Col((Kind)kinds[i]),
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // ---- 说明文字（不显示日志内容；hid.dll 自带日志）----
    RECT rh1 = { S(30), S(384), S(612), S(402) };
    DrawTextIn(target, L"安装：部署 hid.dll 并在游戏运行期间守护（被删约 0.25 秒补回，退出即停）。", rh1,
        ui.fTiny, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT rh2 = { S(30), S(402), S(612), S(420) };
    DrawTextIn(target, L"日志：由 hid.dll 自行记录（r3nz_dll.log），此处不再重复显示。", rh2,
        ui.fTiny, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // ---- 按钮 ----
    DrawButton(target, L"安装", ui.rcInstall, BTN_INSTALL, 1 /*primary*/);
    DrawButton(target, L"刷新状态", ui.rcRefresh, BTN_REFRESH, 0);
    DrawButton(target, L"卸载", ui.rcUninstall, BTN_UNINSTALL, 2 /*danger*/);

    // ---- 消息 ----
    RECT rm = { S(30), S(496), S(612), S(548) };
    DrawTextIn(target, ui.msg, rm, ui.fSmall, Col((Kind)ui.msgKind), DT_LEFT | DT_TOP | DT_WORDBREAK);
}

static void DrawButton(HDC dc, const std::wstring& text, const RECT& r, int id, int kind)
{
    bool enabled = !ui.busy;
    bool hover = enabled && ui.hover == id;
    bool pressed = enabled && ui.pressed == id;
    COLORREF bg, fg, border = 0x00FFFFFF;
    if (kind == 1) {
        bg = pressed ? RGB(30, 64, 175) : (hover ? RGB(29, 78, 216) : RGB(37, 99, 235));
        fg = RGB(255, 255, 255);
    } else if (kind == 2) {
        bg = pressed ? RGB(254, 226, 226) : (hover ? RGB(254, 242, 242) : RGB(255, 255, 255));
        fg = RGB(185, 28, 28);
        border = RGB(252, 165, 165);
    } else {
        bg = pressed ? RGB(219, 234, 254) : (hover ? RGB(239, 246, 255) : RGB(255, 255, 255));
        fg = RGB(30, 58, 138);
        border = RGB(203, 213, 225);
    }
    if (!enabled) {
        if (kind == 1) bg = RGB(147, 160, 190);
        else fg = RGB(148, 163, 184);
    }
    FillRound(dc, r, S(8), bg, border);
    DrawTextIn(dc, text, r, ui.fBold, fg, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static std::wstring CodeHint(DWORD code)
{
    switch (code) {
    case 3:  return L"没找到游戏目录或目录无效";
    case 6:  return L"无法写入安装目录（可能被安全软件拦截），请加白名单或以管理员身份运行";
    case 8:  return L"写入安装目录失败（可能被安全软件拦截）";
    case 9:  return L"写入配置文件失败";
    case 10: return L"无法把 hid.dll 写入游戏目录（被拒绝/占用）。请关闭游戏；若仍失败，把本程序文件夹复制到桌面等普通目录再运行，或右键以管理员身份运行";
    case 11: return L"后台守护启动失败（可能被安全软件拦截）";
    default: return Format(L"退出码 %lu", (unsigned long)code);
    }
}

static std::wstring FailLine(const std::wstring& t)
{
    std::wstring lastAny, lastWarn, lastFail;
    size_t p = 0;
    while (p < t.size()) {
        size_t q = t.find(L'\n', p);
        std::wstring line = q == std::wstring::npos ? t.substr(p) : t.substr(p, q - p);
        while (!line.empty() && (line.back() == L'\r' || line.back() == L'\n')) line.pop_back();
        line = Trim(line);
        if (!line.empty()) {
            lastAny = line;
            if (line.find(L"[WARN]") != std::wstring::npos) lastWarn = line;
            if (line.find(L"[FAIL]") != std::wstring::npos) lastFail = line;
        }
        if (q == std::wstring::npos) break;
        p = q + 1;
    }
    if (!lastFail.empty()) return lastFail;
    if (!lastWarn.empty()) return lastWarn;
    return lastAny;
}

static void DoInstall()
{
    wchar_t buf[1024]{};
    GetWindowTextW(ui.hEdit, buf, _countof(buf));
    std::wstring gd = Trim(buf);
    if (gd.empty()) { SetMsg(L"请先选择游戏目录（League of Legends.exe 所在目录）。", K_DANGER); return; }
    if (!FileExists(Join(gd, L"League of Legends.exe"))) {
        SetMsg(L"所选目录下没有 League of Legends.exe，请重新选择 Game 目录。", K_DANGER);
        return;
    }
    if (!FileExists(Join(g_selfDir, L"hid.dll"))) {
        SetMsg(L"当前文件夹里没有 hid.dll，请把 hid.dll 与本程序放在同一文件夹。", K_DANGER);
        return;
    }
    SetBusy(true);
    SetMsg(L"正在安装：部署 hid.dll 并启动按需守护…", K_MUTED);
    DWORD code = 1;
    std::wstring out;
    bool launched = RunChild({ L"-Install", L"-GameDir", gd }, code, &out);
    SetBusy(false);
    UpdateStatus(false);   // 安装完成后自动刷新一次
    // Do not trust the exit code alone: verify the files really landed.
    HidInfo bakNow = ProbeHid(InstalledDll());
    HidInfo dllNow = ProbeHid(Join(gd, L"hid.dll"));
    if (launched && code == 0 && bakNow.exists && dllNow.exists) {
        if (ReadWatcherPid()) {
            SetMsg(L"安装完成：hid.dll 已部署，后台守护已启动（等待游戏运行；游戏退出后自动结束）。", K_OK);
        } else {
            SetMsg(L"安装完成：hid.dll 已部署，但后台守护未在运行（可能被安全软件拦截）。可点「刷新状态」再确认。", K_WARN);
        }
    } else {
        std::wstring detail = FailLine(out);
        if (detail.empty()) detail = CodeHint(code);
        SetMsg(L"安装未完成：" + detail, K_DANGER);
        if (!out.empty()) MessageBoxW(ui.hwnd, out.c_str(), L"安装失败详情", MB_OK | MB_ICONWARNING);
    }
    InvalidateRect(ui.hwnd, nullptr, FALSE);
    UpdateWindow(ui.hwnd);
}

static void DoUninstall()
{
    wchar_t buf[1024]{};
    GetWindowTextW(ui.hEdit, buf, _countof(buf));
    std::wstring gd = Trim(buf);
    int ans = MessageBoxW(ui.hwnd,
        L"确定要卸载吗？\r\n\r\n将停止后台守护、清理安装目录（含可能存在的启动项），\r\n"
        L"并删除游戏目录中由本程序放入的 hid.dll。\r\n"
        L"（其他文件不受影响）",
        L"卸载确认", MB_YESNO | MB_ICONQUESTION);
    if (ans != IDYES) return;
    SetBusy(true);
    SetMsg(L"正在停止守护并清理…", K_MUTED);
    DWORD code = 1;
    std::wstring out;
    bool launched;
    if (!gd.empty()) launched = RunChild({ L"-Uninstall", L"-GameDir", gd }, code, &out);
    else launched = RunChild({ L"-Uninstall" }, code, &out);
    SetBusy(false);
    UpdateStatus(false);   // 卸载完成后自动刷新一次
    bool rootGone = !DirExists(TargetRoot());
    HidInfo dllAfter;
    if (!gd.empty()) dllAfter = ProbeHid(Join(gd, L"hid.dll"));
    bool ourDllLeft = dllAfter.exists && dllAfter.ours;
    if (launched && code == 0 && rootGone && !ourDllLeft) {
        SetMsg(L"已卸载：后台守护、安装目录与游戏目录中由本程序放入的 hid.dll 均已清理。", K_OK);
    } else {
        std::wstring detail = FailLine(out);
        if (detail.empty()) detail = CodeHint(code);
        SetMsg(L"卸载未完成：" + detail, K_DANGER);
        if (!out.empty()) MessageBoxW(ui.hwnd, out.c_str(), L"卸载失败详情", MB_OK | MB_ICONWARNING);
    }
    InvalidateRect(ui.hwnd, nullptr, FALSE);
    UpdateWindow(ui.hwnd);
}

// 现代文件夹选择对话框（IFileOpenDialog + FOS_PICKFOLDERS），替代旧版树形浏览框。
static bool PickFolder(std::wstring& out)
{
    IFileOpenDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(L"选择 League of Legends.exe 所在的 Game 目录");

    wchar_t buf[1024]{};
    if (ui.hEdit) {
        GetWindowTextW(ui.hEdit, buf, _countof(buf));
        std::wstring cur = Trim(buf);
        if (!cur.empty() && DirExists(cur)) {
            IShellItem* folder = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(cur.c_str(), nullptr, IID_PPV_ARGS(&folder))) && folder) {
                dlg->SetFolder(folder);
                folder->Release();
            }
        }
    }

    bool ok = false;
    if (SUCCEEDED(dlg->Show(ui.hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                out = p;
                CoTaskMemFree(p);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

static void DoBrowse()
{
    std::wstring path;
    if (!PickFolder(path)) return;
    SetWindowTextW(ui.hEdit, path.c_str());
    UpdateStatus(false);
    SetMsg(L"已更新游戏目录。", K_MUTED);
}

// ---------------------------------------------------------------- 拖拽填入
// 【2027-01-02 体验优化】把 Game 目录（或它的上级目录）、League of Legends.exe、
// hid.dll 直接拖进窗口即可填入游戏目录。只读判断，不改任何逻辑路径；
// 校验规则与「浏览…」一致（目录里必须真的有 League of Legends.exe）。
static void HandleDrop(HDROP hdrop)
{
    wchar_t path[MAX_PATH * 4]{};
    UINT n = DragQueryFileW(hdrop, 0, path, _countof(path));
    DragFinish(hdrop);
    if (n == 0) return;

    std::wstring gd;
    DWORD attr = GetFileAttributesW(path);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        gd = path;
    } else {
        // 文件：只认 League of Legends.exe / hid.dll，取其所在目录。
        size_t pos = std::wstring(path).find_last_of(L"\\/");
        std::wstring name = (pos == std::wstring::npos) ? path : (path + pos + 1);
        if (EqualsNoCase(name, L"League of Legends.exe") || EqualsNoCase(name, L"hid.dll")) {
            gd = DirName(path);
        }
    }

    // 拖的是安装根目录时自动下钻一层 Game（WeGame 目录结构常见）。
    if (!gd.empty() && !FileExists(Join(gd, L"League of Legends.exe"))) {
        if (FileExists(Join(gd, L"Game\\League of Legends.exe")))
            gd = Join(gd, L"Game");
    }

    if (gd.empty() || !FileExists(Join(gd, L"League of Legends.exe"))) {
        SetMsg(L"拖拽未生效：请拖入 Game 目录，或其中的 League of Legends.exe / hid.dll。", K_WARN);
        return;
    }

    SetWindowTextW(ui.hEdit, gd.c_str());
    ui.autoFound = true;
    UpdateStatus(false);
    SetMsg(L"已从拖拽填入游戏目录。", K_OK);
    InvalidateRect(ui.hwnd, nullptr, FALSE);
    UpdateWindow(ui.hwnd);
}

static void Activate(int id)
{
    switch (id) {
    case BTN_INSTALL: DoInstall(); break;
    case BTN_REFRESH:
        SetBusy(true);
        UpdateStatus(true);
        SetBusy(false);
        SetMsg(L"状态已刷新。", K_MUTED);
        InvalidateRect(ui.hwnd, nullptr, FALSE);
        UpdateWindow(ui.hwnd);
        break;
    case BTN_UNINSTALL: DoUninstall(); break;
    case BTN_BROWSE: DoBrowse(); break;
    default: break;
    }
    InvalidateRect(ui.hwnd, nullptr, FALSE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        ui.hwnd = hwnd;
        HDC dc = GetDC(hwnd);
        ui.dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
        if (dc) ReleaseDC(hwnd, dc);
        CreateFonts();
        Layout();
        ui.brWhite = CreateSolidBrush(RGB(255, 255, 255));
        ui.hIconBig = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
            S(64), S(64), LR_DEFAULTCOLOR);
        ui.hEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            ui.rcEdit.left + S(8), ui.rcEdit.top + S(6),
            ui.rcEdit.right - ui.rcEdit.left - S(16), ui.rcEdit.bottom - ui.rcEdit.top - S(12),
            hwnd, (HMENU)1001, g_inst, nullptr);
        SendMessageW(ui.hEdit, WM_SETFONT, (WPARAM)ui.fUi, TRUE);
        SendMessageW(ui.hEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(2), S(2)));
        DragAcceptFiles(hwnd, TRUE);   // 体验优化：支持拖拽填入游戏目录
        SetTimer(hwnd, 1, 40, nullptr);   // 首次自动探测游戏目录
        SetTimer(hwnd, 2, 1200, nullptr); // 轻量实时刷新（安装/卸载外也能跟上状态变化）
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) {
            KillTimer(hwnd, 1);
            if (!ui.autoFound) {
                HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
                SetMsg(L"正在查找游戏目录…", K_MUTED);
                UpdateStatus(true);
                SetCursor(old);
                if (!ui.autoFound) SetMsg(L"未自动找到游戏目录：点「浏览…」选择，或直接把 Game 文件夹拖进本窗口。", K_WARN);
                else SetMsg(L"准备就绪。确认游戏目录后点「安装」即可。", K_MUTED);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (wp == 2) {
            if (!ui.busy) {
                UpdateStatus(false);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT cr;
        GetClientRect(hwnd, &cr);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, cr.right - cr.left, cr.bottom - cr.top);
        HGDIOBJ old = SelectObject(mem, bmp);
        Paint(mem);
        BitBlt(dc, 0, 0, cr.right - cr.left, cr.bottom - cr.top, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, RGB(15, 23, 42));
        SetBkColor(dc, RGB(255, 255, 255));
        return (LRESULT)ui.brWhite;
    }
    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        int hit = ui.busy ? BTN_NONE : HitButton(x, y);
        if (hit != ui.hover) {
            ui.hover = hit;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (!ui.tracking) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            ui.tracking = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        ui.tracking = false;
        if (ui.hover != BTN_NONE) { ui.hover = BTN_NONE; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            int hit = ui.busy ? BTN_NONE : HitButton(pt.x, pt.y);
            if (hit >= 0) {
                SetCursor(LoadCursor(nullptr, IDC_HAND));
                return TRUE;
            }
            SetCursor(LoadCursor(nullptr, IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        if (ui.busy) return 0;
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        int hit = HitButton(x, y);
        if (hit >= 0) {
            ui.pressed = hit;
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (ui.pressed >= 0) {
            int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            int id = ui.pressed;
            ui.pressed = BTN_NONE;
            ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
            if (!ui.busy && HitButton(x, y) == id) Activate(id);
        }
        return 0;
    }
    case WM_DROPFILES:
        if (!ui.busy) HandleDrop((HDROP)wp);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_RETURN && !ui.busy) { Activate(BTN_INSTALL); return 0; }
        if (wp == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        if (ui.fTitle) DeleteObject(ui.fTitle);
        if (ui.fUi) DeleteObject(ui.fUi);
        if (ui.fBold) DeleteObject(ui.fBold);
        if (ui.fSmall) DeleteObject(ui.fSmall);
        if (ui.fTiny) DeleteObject(ui.fTiny);
        if (ui.brWhite) DeleteObject(ui.brWhite);
        if (ui.hIconBig) DestroyIcon(ui.hIconBig);
        ui.fTitle = ui.fUi = ui.fBold = ui.fSmall = ui.fTiny = nullptr;
        ui.brWhite = nullptr;
        ui.hIconBig = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND CreateGuiWindow(bool show)
{
    SetProcessDPIAware();
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    wc.hbrBackground = CreateSolidBrush(RGB(244, 246, 251));
    wc.lpszClassName = L"R3nzSkinInjectorGui";
    RegisterClassExW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"R3nzSkin 注入程序", style,
        0, 0, 100, 100, nullptr, nullptr, g_inst, nullptr);
    if (!h) return nullptr;

    // WM_CREATE measured the window's real DPI (GetDC(nullptr) reports 96 even
    // in a DPI-aware process, which used to make the window too small for the
    // scaled layout and clip the right-hand controls at 125%/150% scaling).
    RECT wr{ 0, 0, MulDiv(640, ui.dpi > 0 ? ui.dpi : 96, 96), MulDiv(558, ui.dpi > 0 ? ui.dpi : 96, 96) };
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    int winW = wr.right - wr.left;
    int winH = wr.bottom - wr.top;
    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);
    int px = scrW > winW ? (scrW - winW) / 2 : 0;
    int py = scrH > winH ? (scrH - winH) / 2 : 0;
    SetWindowPos(h, nullptr, px, py, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE);
    if (show) {
        ShowWindow(h, SW_SHOWNORMAL);
        UpdateWindow(h);
    }
    return h;
}

// 【2027-01-02 体验优化】单实例：GUI 只允许跑一个。
// 双击第二次时把已有窗口唤到前台并退出新进程 —— 两个 GUI 同时装/卸
// 会互相踩（一个在写 hid.dll 另一个在删）。互斥体故意持有到进程退出
// 不释放（首实例退出时内核自动回收）；创建失败时放行，绝不因此卡死。
static bool TryFocusExistingGui()
{
    HANDLE m = CreateMutexW(nullptr, TRUE, L"Local\\R3nzSkinInjectorGui");
    if (!m) return false;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND prev = FindWindowW(L"R3nzSkinInjectorGui", nullptr);
        if (prev) {
            if (IsIconic(prev)) ShowWindowAsync(prev, SW_RESTORE);
            SetForegroundWindow(prev);
        }
        CloseHandle(m);
        return true;
    }
    // 首个实例：句柄保持持有（不存全局、不释放），进程退出即回收。
    return false;
}

static int RunGui(bool selfTest)
{
    if (!selfTest && TryFocusExistingGui()) return 0;
    HWND h = CreateGuiWindow(!selfTest);
    if (!h) {
        OutLine(L"[FAIL] 创建窗口失败");
        return 1;
    }
    if (selfTest) {
        // 同步填充一次并输出，不进入消息循环
        std::wstring gd = FindGameDir();
        if (!gd.empty())         SetWindowTextW(ui.hEdit, gd.c_str());
        UpdateStatus(false);
        RECT cr{};
        GetClientRect(h, &cr);
        OutLine(Format(L"GUI_SELFTEST OK dpi=%d client=%ldx%ld gamedir=%s dirstat=%s dll=%s watchers=%s backup=%s startup=%s",
            ui.dpi, (long)cr.right, (long)cr.bottom, gd.c_str(), ui.dirVal.c_str(), ui.dllVal.c_str(),
            ui.procVal.c_str(), ui.bakVal.c_str(), ui.autoVal.c_str()));
        DestroyWindow(h);
        return 0;
    }
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

} // namespace gui

// ---------------------------------------------------------------- 入口

static void InitSelfPath()
{
    wchar_t buf[MAX_PATH * 4]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, _countof(buf));
    g_selfPath = std::wstring(buf, n);
    g_selfDir = DirName(g_selfPath);
}

static void ParseArgs(int argc, wchar_t** argv)
{
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        std::wstring lo = Lower(a);
        auto next = [&](std::wstring& dst) -> bool {
            if (i + 1 >= argc) return false;
            dst = argv[++i];
            return true;
        };
        if (lo == L"-install") g_opt.install = true;
        else if (lo == L"-watch") g_opt.watch = true;
        else if (lo == L"-status") g_opt.status = true;
        else if (lo == L"-uninstall") g_opt.uninstall = true;
        else if (lo == L"-gui") g_opt.gui = true;
        else if (lo == L"-guiselftest") g_opt.guiSelfTest = true;
        else if (lo == L"-installstartup") g_opt.installStartup = true;
        else if (lo == L"-nostartup") g_opt.installStartup = false;  // 兼容旧调用：现在默认就不写
        else if (lo == L"-persistent") g_opt.persistent = true;
        else if (lo == L"-nolaunch") g_opt.noLaunch = true;
        else if (lo == L"-procname") next(g_opt.procName);
        else if (lo == L"-gamewaitms") {
            std::wstring v;
            if (next(v)) g_opt.gameWaitMs = _wtoi(v.c_str());
        }
        else if (lo == L"-gamedir") next(g_opt.gameDir);
        else if (lo == L"-backup") next(g_opt.backup);
        else if (lo == L"-targetroot") next(g_opt.targetRoot);
        else if (lo == L"-startupdir") next(g_opt.startupDir);
        else if (lo == L"-config") next(g_opt.config);
        else if (lo == L"-log") next(g_opt.log);
        else if (lo == L"-intervalms") {
            std::wstring v;
            if (next(v)) g_opt.intervalMs = _wtoi(v.c_str());
        }
    }
    if (argc <= 1) g_opt.gui = true;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    g_inst = inst;
    InitSelfPath();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        ParseArgs(argc, argv);
        LocalFree(argv);
    }
    int rc = 0;
    if (g_opt.watch) rc = StartWatch();
    else if (g_opt.uninstall) rc = CmdUninstall();
    else if (g_opt.status) rc = CmdStatus();
    else if (g_opt.install) rc = CmdInstall();
    else if (g_opt.gui || g_opt.guiSelfTest) rc = gui::RunGui(g_opt.guiSelfTest);
    else rc = gui::RunGui(false);
    CoUninitialize();
    return rc;
}
