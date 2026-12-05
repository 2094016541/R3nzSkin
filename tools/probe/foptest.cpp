#include <Windows.h>
#include <cstdio>
#include <string>
int wmain()
{
    ::SetConsoleOutputCP(CP_UTF8);
    wchar_t tmp[MAX_PATH]{};
    ::GetTempPathW(MAX_PATH, tmp);
    std::wstring p1 = std::wstring(tmp) + L"r3nz_foptest.log";
    FILE* fp = nullptr;
    errno_t rc = ::_wfopen_s(&fp, p1.c_str(), L"w");
    std::printf("TEMP 路径 _wfopen_s: rc=%d fp=%p\n", rc, (void*)fp);
    if (fp) { std::fputs("x\n", fp); std::fclose(fp); std::printf("  写入成功\n"); }
    else std::printf("  失败 (errno=%d)\n", errno);

    // Second check: write into the current working directory instead of a
    // hard-coded absolute path, so this probe stays portable across machines.
    // Run it from the repo root (or pass a directory) and it will drop the log
    // next to wherever it was started.
    std::wstring p2 = L"r3nz_foptest.log";
    fp = nullptr;
    rc = ::_wfopen_s(&fp, p2.c_str(), L"w");
    std::printf("工作区路径 _wfopen_s: rc=%d fp=%p\n", rc, (void*)fp);
    if (fp) { std::fputs("x\n", fp); std::fclose(fp); std::printf("  写入成功\n"); }
    return 0;
}
