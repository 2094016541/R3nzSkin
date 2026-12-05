// 直接复刻 write_marker 的逻辑，打印每一步的实际值，定位它为什么没写出文件。

#include <Windows.h>
#include <cstdio>

static void trace_marker(const wchar_t* prefix, const char* line)
{
	wchar_t dir[MAX_PATH]{};
	DWORD n = ::GetTempPathW(MAX_PATH, dir);
	std::printf("GetTempPathW 返回 n=%lu  dir=\"%ls\"\n", n, dir);
	if (n == 0 || n >= MAX_PATH) {
		std::printf("[!] 在此返回：n 越界\n");
		return;
	}

	wchar_t path[MAX_PATH]{};
	int i = 0;
	for (const wchar_t* p = dir; *p && i < MAX_PATH - 40; ++p)
		path[i++] = *p;
	for (const wchar_t* p = prefix; *p && i < MAX_PATH - 40; ++p)
		path[i++] = *p;
	path[i++] = L'_';

	DWORD pid = ::GetCurrentProcessId();
	wchar_t digits[16]{};
	int d = 0;
	do { digits[d++] = static_cast<wchar_t>(L'0' + (pid % 10u)); pid /= 10u; } while (pid);
	while (d)
		path[i++] = digits[--d];

	for (const wchar_t* p = L".log"; *p; ++p)
		path[i++] = *p;
	path[i] = 0;

	std::printf("拼接路径 \"%ls\"  (长度 %d)\n", path, i);

	const HANDLE f = ::CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (f == INVALID_HANDLE_VALUE) {
		std::printf("[!] CreateFileW 失败, Win32=%lu\n", ::GetLastError());
		return;
	}

	DWORD written = 0;
	const int len = lstrlenA(line);
	const BOOL ok = ::WriteFile(f, line, static_cast<DWORD>(len), &written, nullptr);
	std::printf("WriteFile ok=%d len=%d written=%lu\n", ok, len, written);
	::CloseHandle(f);
	std::printf("[OK] 已写入\n");
}

int wmain()
{
	::SetConsoleOutputCP(CP_UTF8);
	std::printf("当前进程 pid=%lu\n\n", ::GetCurrentProcessId());
	trace_marker(L"r3nz_probe_trace", "trace line\r\n");
	return 0;
}
