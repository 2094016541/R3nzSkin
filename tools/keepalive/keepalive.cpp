// keepalive.exe -- R3nzSkin 的 hid.dll 守护（WPF -> 原生 Win32 单文件 EXE）
//
// 功能与 2026-12-28 的 keepalive.ps1 等价：
//   双击（无参数）      -> 图形界面（安装 / 刷新 / 卸载 / 打开目录）
//   -Install            -> 备份 hid.dll、写登录自启、放回、后台起守护
//   -Watch              -> 守护本体（由安装器/启动项调用，无窗口）
//   -Status             -> 只报告状态，不写文件
//   -Uninstall          -> 停守护、删启动项、删安装目录
//   -GameDir/-Backup/-TargetRoot/-StartupDir/-Config/-IntervalMs/-Log
//   -NoStartup/-NoLaunch/-Gui/-GuiSelfTest
//
// 安全约束保持不变：
//   1. 只在目标 hid.dll 不存在时写入 -> 绝不覆盖客户端放回的官方文件
//   2. 原子写：先 .tmp 再 MoveFile -> 游戏不会读到半写 DLL
//   3. 只碰 Game\hid.dll 这一个路径
//   4. 安装只写文件，不建计划任务、不写注册表
//   5. 升级跟随：游戏目录里换成我们的新版构建时，备份自动更新

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>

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

struct Options {
    bool install = false;
    bool watch = false;
    bool status = false;
    bool uninstall = false;
    bool gui = false;
    bool guiSelfTest = false;
    bool noStartup = false;
    bool noLaunch = false;
    std::wstring gameDir;
    std::wstring backup;
    std::wstring targetRoot;
    std::wstring startupDir;
    std::wstring config;
    std::wstring log;
    int intervalMs = 50;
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
    return Join(LocalAppData(), L"R3nzSkin");
}

static std::wstring StartupDir()
{
    if (!g_opt.startupDir.empty()) return g_opt.startupDir;
    return KnownFolder(FOLDERID_Startup);
}

static std::wstring StartupCmd() { return Join(StartupDir(), L"R3nzSkinKeepAlive.cmd"); }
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

static void WriteWatchConfig(const std::wstring& path)
{
    std::wstring j = L"{\"GameDir\":\"" + JsonEscape(g_opt.gameDir) + L"\",\"Backup\":\"" +
        JsonEscape(InstalledDll()) + L"\",\"Log\":\"" + JsonEscape(InstalledLog()) +
        L"\",\"IntervalMs\":" + std::to_wstring(g_opt.intervalMs) + L"}";
    WriteAllText(path, j, false);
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
    int iv = 0;
    if (JsonFindInt(t, L"IntervalMs", iv) && iv > 0) g_opt.intervalMs = iv;
    return true;
}

// ---------------------------------------------------------------- 游戏目录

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
    auto best = cands.begin();
    for (auto it = cands.begin(); it != cands.end(); ++it) {
        if (CompareFileTime(&it->second, &best->second) > 0) best = it;
    }
    return best->first;
}

static bool IsOurBuild(const std::wstring& p)
{
    std::vector<unsigned char> b;
    if (!ReadAllBytes(p, b)) return false;
    if (b.size() < 200000) return false;
    static const char needle[] = "R3nzSkinStartWorker";
    const size_t nlen = sizeof(needle) - 1;
    if (b.size() < nlen) return false;
    auto it = std::search(b.begin(), b.end(), needle, needle + nlen);
    return it != b.end();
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

    WriteLog(L"START gamedir=" + g_opt.gameDir + L" backup=" + g_opt.backup +
        L" interval=" + std::to_wstring(g_opt.intervalMs) + L"ms");
    WritePidFile(pidPath);
    RestoreHid(dst, tmp, g_opt.backup);
    UpdateBackupIfUpgraded(dst, g_opt.backup);

    uint64_t lastSig = 0;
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
        Sleep((DWORD)(g_opt.intervalMs > 0 ? g_opt.intervalMs : 50));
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

static bool RunChild(const std::vector<std::wstring>& args, DWORD& exitCode)
{
    std::wstring cmd = QuoteArg(g_selfPath);
    for (auto& a : args) cmd += L" " + QuoteArg(a);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
        nullptr, nullptr, &si, &pi)) {
        exitCode = GetLastError();
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    exitCode = code;
    return true;
}

static DWORD SpawnWatcher()
{
    std::wstring cmd = QuoteArg(InstalledExe()) + L" -Watch -GameDir " + QuoteArg(g_opt.gameDir) +
        L" -Backup " + QuoteArg(InstalledDll()) + L" -Log " + QuoteArg(InstalledLog());
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    if (!CreateProcessW(InstalledExe().c_str(), buf.data(), nullptr, nullptr, FALSE,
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
    OutLine(L"备份文件 ：" + InstalledDll() + (FileExists(InstalledDll()) ? L"  [存在]" : L"  [缺失]"));
    OutLine(L"登录自启 ：" + StartupCmd() + (FileExists(StartupCmd()) ? L"  [已启用]" : L"  [未启用]"));
    DWORD pid = ReadWatcherPid();
    if (pid) OutLine(L"守护进程 ：运行中（PID " + std::to_wstring(pid) + L"）");
    else OutLine(L"守护进程 ：未运行");
    if (!gd.empty()) {
        std::wstring d = Join(gd, L"hid.dll");
        if (FileExists(d)) {
            WIN32_FILE_ATTRIBUTE_DATA ad{};
            uint64_t len = 0;
            if (GetFileAttributesExW(d.c_str(), GetFileExInfoStandard, &ad))
                len = ((uint64_t)ad.nFileSizeHigh << 32) | ad.nFileSizeLow;
            OutLine(L"游戏目录 ：" + d + L"  [存在 " + std::to_wstring(len) + L" 字节 / " +
                (IsOurBuild(d) ? L"我们的构建" : L"非我们的文件") + L"]");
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
        OutLine(L"       请把 hid.dll 与 keepalive.exe 放在同一个文件夹里。");
        return 1;
    }
    std::wstring gd = FindGameDir();
    if (gd.empty() || !DirExists(gd)) {
        OutLine(L"[FAIL] 没找到 League of Legends.exe，请指定游戏目录，例如：");
        OutLine(L"       keepalive.exe -Install -GameDir \"D:\\Game\\weGameApps\\英雄联盟\\Game\"");
        return 3;
    }
    g_opt.gameDir = gd;
    OutLine(L"游戏目录：" + g_opt.gameDir);

    const std::wstring root = TargetRoot();
    if (!DirExists(root)) CreateDirectoryW(root.c_str(), nullptr);

    const std::wstring instExe = InstalledExe();
    if (!EqualsNoCase(g_selfPath, instExe)) CopyFileW(g_selfPath.c_str(), instExe.c_str(), FALSE);
    CopyFileW(srcDll.c_str(), InstalledDll().c_str(), FALSE);
    OutLine(L"已备份到：" + root);

    const std::wstring cfgPath = Join(root, L"watch.json");
    WriteWatchConfig(cfgPath);

    if (!g_opt.noStartup) {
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
                L"rem R3nzSkin keepalive - generated by keepalive.exe -Install\r\n"
                L"rem delete this .cmd to disable autostart\r\n"
                L"start \"\" /min \"" + exeRef + L"\" -Watch -Config \"" + cfgRef + L"\"\r\n";
            WriteAllText(StartupCmd(), line, false);
            OutLine(L"已添加登录自启：" + StartupCmd());
        } else {
            OutLine(L"[WARN] 安装目录路径含非 ASCII 字符，未写登录自启（可手动创建快捷方式）");
        }
    }

    const std::wstring dst = Join(g_opt.gameDir, L"hid.dll");
    if (!FileExists(dst)) {
        const std::wstring tmpDeploy = Join(g_opt.gameDir, L"hid.r3nz.install.tmp");
        if (CopyFileW(InstalledDll().c_str(), tmpDeploy.c_str(), FALSE) &&
            MoveFileExW(tmpDeploy.c_str(), dst.c_str(), 0)) {
            OutLine(L"已放回：" + dst);
        } else {
            DeleteFileW(tmpDeploy.c_str());
            if (FileExists(dst)) OutLine(L"目标已存在，不覆盖：" + dst);
            else OutLine(L"[WARN] 放回失败（可能需要管理员权限）");
        }
    } else {
        OutLine(L"目标已存在，不覆盖：" + dst);
    }

    if (!g_opt.noLaunch) {
        DeleteFileW(StopFlagPath(InstalledDll()).c_str());
        DWORD pid = SpawnWatcher();
        if (pid) OutLine(L"守护已在后台启动（PID " + std::to_wstring(pid) + L"）。");
        else OutLine(L"[WARN] 后台启动失败：" + std::to_wstring(GetLastError()));
    }

    OutLine(L"");
    OutLine(L"完成。以后不需要再手动复制 hid.dll；被删会自动补回（约 50ms 内）。");
    OutLine(L"查看状态：keepalive.exe -Status");
    OutLine(L"取消自启：删除 " + StartupCmd());
    OutLine(L"彻底卸载：keepalive.exe -Uninstall");
    return 0;
}

static int CmdUninstall()
{
    DWORD pid = ReadWatcherPid();
    const std::wstring root = TargetRoot();
    const std::wstring stopFlag = Join(root, L"stop.flag");
    if (pid) {
        WriteAllText(stopFlag, L"stop", false);
        OutLine(L"已请求守护进程退出（等待 2 秒）...");
        for (int i = 0; i < 20; ++i) {
            Sleep(200);
            if (!ProcessAlive(pid)) break;
        }
        if (ProcessAlive(pid)) OutLine(L"[WARN] 守护进程未在 3 秒内退出（可能需要手动结束）");
    } else {
        OutLine(L"守护进程：未在运行");
    }

    if (FileExists(StartupCmd())) {
        if (DeleteFileW(StartupCmd().c_str())) OutLine(L"已删除登录自启：" + StartupCmd());
        else OutLine(L"[WARN] 启动项删除失败：" + StartupCmd());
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
        }
    }
    OutLine(L"");
    OutLine(L"卸载完成。游戏目录里的 hid.dll 未动（需要的话手动删除）。");
    return 0;
}

// ---------------------------------------------------------------- GUI（Win32 + GDI）

namespace gui {

struct Rect { int l, t, r, b; };
static bool InRect(const RECT& r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

enum Btn { BTN_NONE = -1, BTN_INSTALL = 0, BTN_REFRESH, BTN_OPEN, BTN_UNINSTALL, BTN_BROWSE, BTN_LOG, BTN_COUNT };
enum Kind { K_MUTED = 0, K_TEXT, K_OK, K_WARN, K_DANGER };

struct UiState {
    HWND hwnd = nullptr;
    HWND hEdit = nullptr;
    HFONT fTitle = nullptr, fUi = nullptr, fBold = nullptr, fSmall = nullptr, fMono = nullptr;
    HBRUSH brWhite = nullptr;
    int dpi = 96;
    int hover = BTN_NONE;
    int pressed = BTN_NONE;
    bool busy = false;
    bool tracking = false;

    RECT rcEdit{}, rcBrowse{}, rcInstall{}, rcRefresh{}, rcOpen{}, rcUninstall{}, rcLogLink{};

    // 状态卡片内容
    std::wstring gameVal, dllVal, procVal, autoVal, bakVal;
    int gameKind = K_MUTED, dllKind = K_MUTED, procKind = K_MUTED, autoKind = K_MUTED, bakKind = K_MUTED;
    std::wstring badge = L"守护未运行";
    int badgeKind = K_MUTED;
    std::wstring logText = L"（暂无日志）";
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
    std::wstring text;
    wchar_t buf[1024]{};
    if (ui.hEdit) {
        int n = GetWindowTextW(ui.hEdit, buf, _countof(buf));
        text = n > 0 ? Trim(buf) : L"";
    }
    std::wstring gd = text;
    if (gd.empty() && probe) {
        gd = FindGameDir();
        if (!gd.empty() && ui.hEdit) {
            SetWindowTextW(ui.hEdit, gd.c_str());
            ui.autoFound = true;
        }
    }
    if (!gd.empty()) {
        ui.gameVal = gd;
        ui.gameKind = K_TEXT;
        std::wstring d = Join(gd, L"hid.dll");
        if (FileExists(d)) {
            WIN32_FILE_ATTRIBUTE_DATA ad{};
            uint64_t len = 0;
            if (GetFileAttributesExW(d.c_str(), GetFileExInfoStandard, &ad))
                len = ((uint64_t)ad.nFileSizeHigh << 32) | ad.nFileSizeLow;
            std::wstring k = IsOurBuild(d) ? L"我们的构建" : L"非我们的文件";
            ui.dllVal = Format(L"存在 · %llu 字节 · %s", (unsigned long long)len, k.c_str());
            ui.dllKind = IsOurBuild(d) ? K_OK : K_WARN;
        } else {
            ui.dllVal = L"缺失";
            ui.dllKind = K_WARN;
        }
    } else {
        ui.gameVal = L"未找到（请点「选择文件夹」）";
        ui.gameKind = K_WARN;
        ui.dllVal = L"—";
        ui.dllKind = K_MUTED;
    }
    DWORD pid = ReadWatcherPid();
    if (pid) {
        ui.procVal = Format(L"运行中 · 1 个（PID %lu）", (unsigned long)pid);
        ui.procKind = K_OK;
        ui.badge = L"守护运行中";
        ui.badgeKind = K_OK;
    } else {
        ui.procVal = L"未运行";
        ui.procKind = K_WARN;
        ui.badge = L"守护未运行";
        ui.badgeKind = K_MUTED;
    }
    if (FileExists(StartupCmd())) { ui.autoVal = L"已启用"; ui.autoKind = K_OK; }
    else { ui.autoVal = L"未启用"; ui.autoKind = K_MUTED; }
    if (FileExists(InstalledDll())) {
        WIN32_FILE_ATTRIBUTE_DATA ad{};
        uint64_t len = 0;
        if (GetFileAttributesExW(InstalledDll().c_str(), GetFileExInfoStandard, &ad))
            len = ((uint64_t)ad.nFileSizeHigh << 32) | ad.nFileSizeLow;
        ui.bakVal = Format(L"存在 · %llu 字节", (unsigned long long)len);
        ui.bakKind = K_TEXT;
    } else {
        ui.bakVal = L"缺失（尚未安装）";
        ui.bakKind = K_MUTED;
    }

    // 最近 5 行日志
    ui.logText = L"（暂无日志）";
    bool ok = false;
    std::wstring t = ReadTextAuto(InstalledLog(), ok);
    if (ok && !t.empty()) {
        std::vector<std::wstring> lines;
        size_t p = 0;
        while (p <= t.size()) {
            size_t q = t.find(L'\n', p);
            std::wstring ln = q == std::wstring::npos ? t.substr(p) : t.substr(p, q - p);
            while (!ln.empty() && (ln.back() == L'\r' || ln.back() == L'\n')) ln.pop_back();
            if (!ln.empty()) lines.push_back(ln);
            if (q == std::wstring::npos) break;
            p = q + 1;
        }
        if (!lines.empty()) {
            size_t start = lines.size() > 5 ? lines.size() - 5 : 0;
            std::wstring txt;
            for (size_t i = start; i < lines.size(); ++i) {
                if (i > start) txt += L"\r\n";
                txt += lines[i];
            }
            ui.logText = txt;
        }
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
    ui.rcEdit = { S(104), S(88), S(484), S(122) };
    ui.rcBrowse = { S(492), S(88), S(592), S(122) };
    ui.rcInstall = { S(28), S(486), S(212), S(528) };
    ui.rcRefresh = { S(232), S(486), S(326), S(528) };
    ui.rcOpen = { S(338), S(486), S(452), S(528) };
    ui.rcUninstall = { S(464), S(486), S(558), S(528) };
    ui.rcLogLink = { S(470), S(352), S(580), S(376) };
}

static void CreateFonts()
{
    int hTitle = -MulDiv(24, ui.dpi, 96);
    int hUi = -MulDiv(13, ui.dpi, 96);
    int hSmall = -MulDiv(12, ui.dpi, 96);
    int hMono = -MulDiv(11, ui.dpi, 96);
    const wchar_t* fam = L"Microsoft YaHei UI";
    ui.fTitle = CreateFontW(hTitle, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, fam);
    ui.fUi = CreateFontW(hUi, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, fam);
    ui.fBold = CreateFontW(hUi, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, fam);
    ui.fSmall = CreateFontW(hSmall, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, fam);
    ui.fMono = CreateFontW(hMono, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Consolas");
}

static int HitButton(int x, int y)
{
    if (InRect(ui.rcInstall, x, y)) return BTN_INSTALL;
    if (InRect(ui.rcRefresh, x, y)) return BTN_REFRESH;
    if (InRect(ui.rcOpen, x, y)) return BTN_OPEN;
    if (InRect(ui.rcUninstall, x, y)) return BTN_UNINSTALL;
    if (InRect(ui.rcBrowse, x, y)) return BTN_BROWSE;
    if (InRect(ui.rcLogLink, x, y)) return BTN_LOG;
    return BTN_NONE;
}

static void DrawButton(HDC dc, const std::wstring& text, const RECT& r, int id, int kind);

static void Paint(HDC target)
{
    RECT cr;
    GetClientRect(ui.hwnd, &cr);
    HBRUSH bg = CreateSolidBrush(RGB(248, 250, 252));
    FillRect(target, &cr, bg);
    DeleteObject(bg);

    // 双击缓冲
    // 标题 + 徽标
    RECT rt = { S(30), S(20), S(420), S(60) };
    DrawTextIn(target, L"R3nzSkin 守护", rt, ui.fTitle, RGB(15, 23, 42), DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    int badgeW = S(112);
    RECT rb = { S(600) - badgeW, S(24), S(600), S(52) };
    COLORREF badgeBg = ui.badgeKind == K_OK ? RGB(220, 252, 231) : RGB(226, 232, 240);
    FillRound(target, rb, S(13), badgeBg, 0x00FFFFFF);
    DrawTextIn(target, ui.badge, rb, ui.fBold, Col((Kind)ui.badgeKind), DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RECT rs = { S(30), S(56), S(610), S(80) };
    DrawTextIn(target, L"自动放回被客户端删除的 hid.dll · 删除后约 50ms 恢复", rs, ui.fSmall,
        RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // 游戏目录行
    RECT rl = { S(30), S(88), S(100), S(122) };
    DrawTextIn(target, L"游戏目录", rl, ui.fSmall, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    FillRound(target, ui.rcEdit, S(5), RGB(255, 255, 255), RGB(203, 213, 225));
    DrawButton(target, L"选择文件夹", ui.rcBrowse, BTN_BROWSE, 0 /*secondary*/);

    // 状态卡片
    RECT card = { S(28), S(138), S(592), S(336) };
    FillRound(target, card, S(8), RGB(255, 255, 255), RGB(226, 232, 240));
    const wchar_t* labels[5] = { L"游戏目录", L"hid.dll", L"守护进程", L"登录自启", L"备份文件" };
    std::wstring vals[5] = { ui.gameVal, ui.dllVal, ui.procVal, ui.autoVal, ui.bakVal };
    int kinds[5] = { ui.gameKind, ui.dllKind, ui.procKind, ui.autoKind, ui.bakKind };
    for (int i = 0; i < 5; ++i) {
        int y = S(154 + i * 36);
        RECT rk = { S(50), y, S(160), y + S(24) };
        DrawTextIn(target, labels[i], rk, ui.fSmall, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT rv = { S(168), y, S(574), y + S(24) };
        DrawTextIn(target, vals[i], rv, ui.fSmall, Col((Kind)kinds[i]), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    // 日志卡片
    RECT lcard = { S(28), S(348), S(592), S(476) };
    FillRound(target, lcard, S(8), RGB(255, 255, 255), RGB(226, 232, 240));
    RECT rlh = { S(46), S(354), S(300), S(376) };
    DrawTextIn(target, L"最近日志", rlh, ui.fSmall, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT rlink = ui.rcLogLink;
    DrawTextIn(target, L"打开日志文件", rlink, ui.fSmall, RGB(30, 58, 138),
        DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    RECT rlog = { S(46), S(382), S(574), S(468) };
    DrawTextIn(target, ui.logText, rlog, ui.fMono, RGB(100, 116, 139), DT_LEFT | DT_TOP | DT_WORDBREAK);

    // 按钮
    DrawButton(target, L"安装并启动守护", ui.rcInstall, BTN_INSTALL, 1 /*primary*/);
    DrawButton(target, L"刷新状态", ui.rcRefresh, BTN_REFRESH, 0);
    DrawButton(target, L"打开安装目录", ui.rcOpen, BTN_OPEN, 0);
    DrawButton(target, L"卸载守护", ui.rcUninstall, BTN_UNINSTALL, 2 /*danger*/);

    // 消息
    RECT rm = { S(30), S(544), S(602), S(590) };
    DrawTextIn(target, ui.msg, rm, ui.fSmall, Col((Kind)ui.msgKind), DT_LEFT | DT_TOP | DT_WORDBREAK);
}

static void DrawButton(HDC dc, const std::wstring& text, const RECT& r, int id, int kind)
{
    bool enabled = !ui.busy;
    bool hover = enabled && ui.hover == id;
    bool pressed = enabled && ui.pressed == id;
    COLORREF bg, fg, border = 0x00FFFFFF;
    if (kind == 1) {
        bg = pressed ? RGB(23, 45, 110) : (hover ? RGB(30, 64, 175) : RGB(30, 58, 138));
        fg = RGB(255, 255, 255);
    } else if (kind == 2) {
        bg = pressed ? RGB(254, 226, 226) : (hover ? RGB(254, 242, 242) : RGB(255, 255, 255));
        fg = RGB(220, 38, 38);
        border = RGB(254, 202, 202);
    } else {
        bg = pressed ? RGB(219, 234, 254) : (hover ? RGB(239, 246, 255) : RGB(255, 255, 255));
        fg = RGB(30, 58, 138);
        border = RGB(203, 213, 225);
    }
    if (!enabled) {
        if (kind == 1) bg = RGB(147, 160, 190);
        else fg = RGB(148, 163, 184);
    }
    FillRound(dc, r, S(6), bg, border);
    DrawTextIn(dc, text, r, ui.fBold, fg, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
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
        SetMsg(L"当前文件夹里没有 hid.dll，请把 hid.dll 与 keepalive.exe 放在同一文件夹。", K_DANGER);
        return;
    }
    SetBusy(true);
    SetMsg(L"正在安装并启动守护…", K_MUTED);
    DWORD code = 1;
    RunChild({ L"-Install", L"-GameDir", gd }, code);
    SetBusy(false);
    UpdateStatus(false);
    if (code == 0) SetMsg(L"安装完成，守护已在后台运行；以后被删会自动补回。", K_OK);
    else SetMsg(Format(L"安装失败（退出码 %lu）。可用 keepalive.exe -Install 查看详细输出。", (unsigned long)code), K_DANGER);
    InvalidateRect(ui.hwnd, nullptr, FALSE);
    UpdateWindow(ui.hwnd);
}

static void DoUninstall()
{
    int ans = MessageBoxW(ui.hwnd,
        L"确定要卸载守护吗？\r\n\r\n将停止守护进程、删除登录自启与安装目录。\r\n游戏目录里的 hid.dll 不会被删除。",
        L"卸载确认", MB_YESNO | MB_ICONQUESTION);
    if (ans != IDYES) return;
    SetBusy(true);
    SetMsg(L"正在停止守护并清理…", K_MUTED);
    DWORD code = 1;
    RunChild({ L"-Uninstall" }, code);
    SetBusy(false);
    UpdateStatus(false);
    if (code == 0) SetMsg(L"已卸载完成。需要时重新点「安装并启动守护」即可。", K_OK);
    else SetMsg(Format(L"卸载未完全成功（退出码 %lu）。请稍后重试。", (unsigned long)code), K_DANGER);
    InvalidateRect(ui.hwnd, nullptr, FALSE);
    UpdateWindow(ui.hwnd);
}

static void DoBrowse()
{
    BROWSEINFOW bi{};
    bi.hwndOwner = ui.hwnd;
    bi.lpszTitle = L"选择 League of Legends.exe 所在的 Game 目录";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return;
    wchar_t path[MAX_PATH]{};
    if (SHGetPathFromIDListW(pidl, path)) {
        SetWindowTextW(ui.hEdit, path);
        UpdateStatus(false);
        SetMsg(L"已更新游戏目录。", K_MUTED);
    }
    CoTaskMemFree(pidl);
}

static void Activate(int id)
{
    switch (id) {
    case BTN_INSTALL: DoInstall(); break;
    case BTN_REFRESH:
        SetBusy(true);
        UpdateStatus(false);
        SetBusy(false);
        SetMsg(L"状态已刷新。", K_MUTED);
        InvalidateRect(ui.hwnd, nullptr, FALSE);
        UpdateWindow(ui.hwnd);
        break;
    case BTN_OPEN:
        if (DirExists(TargetRoot())) ShellExecuteW(nullptr, L"open", TargetRoot().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        else SetMsg(L"安装目录还不存在：" + TargetRoot() + L"（尚未安装）", K_MUTED);
        break;
    case BTN_UNINSTALL: DoUninstall(); break;
    case BTN_BROWSE: DoBrowse(); break;
    case BTN_LOG:
        if (FileExists(InstalledLog())) ShellExecuteW(nullptr, L"open", L"notepad.exe", InstalledLog().c_str(), nullptr, SW_SHOWNORMAL);
        else SetMsg(L"还没有日志（守护尚未运行过）。", K_MUTED);
        break;
    default: break;
    }
    InvalidateRect(ui.hwnd, nullptr, FALSE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        ui.hwnd = hwnd;
        CreateFonts();
        ui.brWhite = CreateSolidBrush(RGB(255, 255, 255));
        HDC dc = GetDC(hwnd);
        ui.dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
        if (dc) ReleaseDC(hwnd, dc);
        Layout();
        ui.hEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            ui.rcEdit.left + S(4), ui.rcEdit.top + S(4),
            ui.rcEdit.right - ui.rcEdit.left - S(8), ui.rcEdit.bottom - ui.rcEdit.top - S(8),
            hwnd, (HMENU)1001, g_inst, nullptr);
        SendMessageW(ui.hEdit, WM_SETFONT, (WPARAM)ui.fUi, TRUE);
        SendMessageW(ui.hEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(4), S(4)));
        SetTimer(hwnd, 1, 40, nullptr);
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
                SetMsg(L"准备就绪。点击「安装并启动守护」即可。", K_MUTED);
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
    case WM_KEYDOWN:
        if (wp == VK_RETURN && !ui.busy) { Activate(BTN_INSTALL); return 0; }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        if (ui.fTitle) DeleteObject(ui.fTitle);
        if (ui.fUi) DeleteObject(ui.fUi);
        if (ui.fBold) DeleteObject(ui.fBold);
        if (ui.fSmall) DeleteObject(ui.fSmall);
        if (ui.fMono) DeleteObject(ui.fMono);
        if (ui.brWhite) DeleteObject(ui.brWhite);
        ui.fTitle = ui.fUi = ui.fBold = ui.fSmall = ui.fMono = nullptr;
        ui.brWhite = nullptr;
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
    wc.hbrBackground = CreateSolidBrush(RGB(248, 250, 252));
    wc.lpszClassName = L"R3nzSkinKeepAliveGui";
    RegisterClassExW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    int dpi = 96;
    HDC sdc = GetDC(nullptr);
    if (sdc) { dpi = GetDeviceCaps(sdc, LOGPIXELSX); ReleaseDC(nullptr, sdc); }
    RECT wr{ 0, 0, MulDiv(640, dpi, 96), MulDiv(606, dpi, 96) };
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    int winW = wr.right - wr.left;
    int winH = wr.bottom - wr.top;
    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);
    int px = scrW > winW ? (scrW - winW) / 2 : 0;
    int py = scrH > winH ? (scrH - winH) / 2 : 0;
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"R3nzSkin 守护", style,
        px, py, winW, winH,
        nullptr, nullptr, g_inst, nullptr);
    if (!h) return nullptr;
    if (show) {
        ShowWindow(h, SW_SHOWNORMAL);
        UpdateWindow(h);
    }
    return h;
}

static int RunGui(bool selfTest)
{
    HWND h = CreateGuiWindow(!selfTest);
    if (!h) {
        OutLine(L"[FAIL] 创建窗口失败");
        return 1;
    }
    if (selfTest) {
        // 同步填充一次并输出，不进入消息循环
        std::wstring gd = FindGameDir();
        if (!gd.empty()) SetWindowTextW(ui.hEdit, gd.c_str());
        UpdateStatus(false);
        OutLine(Format(L"GUI_SELFTEST OK gamedir=%s watchers=%s backup=%s startup=%s",
            ui.gameVal.c_str(), ui.procVal.c_str(), ui.bakVal.c_str(), ui.autoVal.c_str()));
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
        else if (lo == L"-nostartup") g_opt.noStartup = true;
        else if (lo == L"-nolaunch") g_opt.noLaunch = true;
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
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        ParseArgs(argc, argv);
        LocalFree(argv);
    }
    if (g_opt.watch) return StartWatch();
    if (g_opt.uninstall) return CmdUninstall();
    if (g_opt.status) return CmdStatus();
    if (g_opt.install) return CmdInstall();
    if (g_opt.gui || g_opt.guiSelfTest) return gui::RunGui(g_opt.guiSelfTest);
    return gui::RunGui(false);
}
