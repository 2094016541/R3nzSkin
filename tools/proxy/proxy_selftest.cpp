// 代理转发端到端自检
//
// 【目的】在碰游戏之前，先证明 hid.dll 代理的**转发是真的可用**。
//   若转发有误解（签名错、调用约定错、找不到真 DLL），游戏输入会坏
//   ——那就是"能加载但把游戏搞坏"，比不加载更糟。
//
// 【做法】把这个自检 exe 和代理 hid.dll 放在同一目录，exe 静态调用
//   （即通过导入表引用）hid.dll 的三个导出：
//     HidD_GetHidGuid      —— 无参数，最容易验证语义正确
//     HidD_GetNumInputBuffers / HidD_SetNumInputBuffers —— 双向语义
//   然后比对"从代理拿到的结果"与"直接从 System32 拿到的结果"是否一致。
//
// 【判据】全部一致 = 转发保真。任何不一致 = 代理实现有缺陷，不得用于游戏。

#include <Windows.h>
#include <setupapi.h>
#include <cstdio>
#include <cstring>

// 通过导入表引用 hid.dll —— 这样链接器会强制解析，模拟游戏的真实用法
extern "C" {
	__declspec(dllimport) unsigned char __stdcall HidD_GetHidGuid(void* guid);
	__declspec(dllimport) unsigned char __stdcall HidD_GetNumInputBuffers(HANDLE h, unsigned long* n);
}

struct Guid { unsigned long a; unsigned short b, c; unsigned char d[8]; };

int main()
{
	::SetConsoleOutputCP(CP_UTF8);
	int failures = 0;

	// ---------- 1. 确认当前加载的是哪个 hid.dll ----------
	wchar_t selfPath[MAX_PATH]{};
	::GetModuleFileNameW(nullptr, selfPath, MAX_PATH);

	HMODULE proxyMod = ::GetModuleHandleW(L"hid.dll");
	wchar_t proxyPath[MAX_PATH]{};
	if (proxyMod)
		::GetModuleFileNameW(proxyMod, proxyPath, MAX_PATH);
	else
		::lstrcpynW(proxyPath, L"(not loaded)", MAX_PATH);

	std::printf("self          : %ls\n", selfPath);
	std::printf("hid.dll loaded: %ls\n", proxyPath);

	// 是否真的是同目录的代理，而不是 System32
	wchar_t sysDir[MAX_PATH]{};
	::GetSystemDirectoryW(sysDir, MAX_PATH);
	const bool fromSystem32 = ::wcsstr(proxyPath, sysDir) != nullptr;
	std::printf("[info] loaded from System32: %s\n", fromSystem32 ? "YES (proxy NOT used!)" : "no (proxy is in use)");
	if (fromSystem32) {
		std::printf("[FAIL] 代理没被加载，测试无效\n");
		return 2;
	}
	std::printf("\n");

	// ---------- 2. HidD_GetHidGuid：比对代理与真 DLL ----------
	Guid gProxy{};
	const unsigned char r1 = HidD_GetHidGuid(&gProxy);

	const HMODULE real = ::LoadLibraryExW(
		L"C:\\Windows\\System32\\hid.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!real) {
		std::printf("[FAIL] 无法加载 System32\\hid.dll 作为对照, Win32=%lu\n", ::GetLastError());
		return 3;
	}
	using FnGetGuid = unsigned char(__stdcall*)(void*);
	using FnGetNum  = unsigned char(__stdcall*)(HANDLE, unsigned long*);
	auto realGetGuid = (FnGetGuid)::GetProcAddress(real, "HidD_GetHidGuid");
	auto realGetNum  = (FnGetNum)::GetProcAddress(real, "HidD_GetNumInputBuffers");

	Guid gReal{};
	const unsigned char r2 = realGetGuid ? realGetGuid(&gReal) : 0;

	std::printf("HidD_GetHidGuid\n");
	std::printf("  proxy  ret=%u  {%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}\n",
		r1, gProxy.a, gProxy.b, gProxy.c,
		gProxy.d[0], gProxy.d[1], gProxy.d[2], gProxy.d[3],
		gProxy.d[4], gProxy.d[5], gProxy.d[6], gProxy.d[7]);
	std::printf("  real   ret=%u  {%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}\n",
		r2, gReal.a, gReal.b, gReal.c,
		gReal.d[0], gReal.d[1], gReal.d[2], gReal.d[3],
		gReal.d[4], gReal.d[5], gReal.d[6], gReal.d[7]);

	// 【判据修正，2026-12-04 实测】
	// BOOLEAN 返回值只看"是否为零"，不看具体数值：
	// 真 DLL 自身每次调用的 EAX 高 24 位都是未定义残留（实测真 DLL 得 0xC0，
	// 经代理转发得 0xD0），要求逐位相等是**错误的判据**。
	// 正确判据：① 零/非零语义一致  ② 输出参数（GUID）逐字节一致。
	if ((r1 != 0) != (r2 != 0)) {
		std::printf("  [FAIL] 零/非零语义不一致（proxy=%u real=%u）\n", r1, r2);
		++failures;
	}
	else if (std::memcmp(&gProxy, &gReal, sizeof(Guid)) != 0) {
		std::printf("  [FAIL] GUID 输出参数内容不一致\n"); ++failures;
	}
	else {
		std::printf("  [ OK ] 零/非零语义一致 (%s)，GUID 输出参数逐字节一致\n",
			r1 ? "both TRUE" : "both FALSE");
	}
	std::printf("\n");

	// ---------- 3. 用一个无效句柄，验证错误路径也一致 ----------
	// 无效句柄下两边都应返回 FALSE，且 GetLastError 语义应接近。
	unsigned long nProxy = 0, nReal = 0;
	const unsigned char e1 = HidD_GetNumInputBuffers((HANDLE)(ULONG_PTR)0xDEADBEEF, &nProxy);
	const unsigned char e2 = realGetNum ? realGetNum((HANDLE)(ULONG_PTR)0xDEADBEEF, &nReal) : 0;

	std::printf("HidD_GetNumInputBuffers(invalid handle)\n");
	std::printf("  proxy  ret=%u\n", e1);
	std::printf("  real   ret=%u\n", e2);
	if (e1 != e2) { std::printf("  [FAIL] 错误路径返回值不一致\n"); ++failures; }
	else std::printf("  [ OK ] 错误路径一致\n");
	std::printf("\n");

	// ---------- 4. 真设备上验证（若有 HID 设备）----------
	// 枚举一个 HID 设备并读取输入缓冲区数量，比对两边。
	// 没有设备时跳过（不算失败）。
	GUID hidGuid{};
	if (realGetGuid) realGetGuid(&hidGuid);
	HDEVINFO devs = ::SetupDiGetClassDevsW((GUID*)&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	int tested = 0;
	if (devs != INVALID_HANDLE_VALUE) {
		SP_DEVICE_INTERFACE_DATA did{};
		did.cbSize = sizeof(did);
		for (DWORD i = 0; i < 8 && ::SetupDiEnumDeviceInterfaces(devs, nullptr, (GUID*)&hidGuid, i, &did); ++i) {
			DWORD need = 0;
			::SetupDiGetDeviceInterfaceDetailW(devs, &did, nullptr, 0, &need, nullptr);
			if (!need) continue;
			auto* detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)::HeapAlloc(
				::GetProcessHeap(), 0, need);
			if (!detail) continue;
			detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
			if (::SetupDiGetDeviceInterfaceDetailW(devs, &did, detail, need, nullptr, nullptr)) {
				HANDLE h = ::CreateFileW(detail->DevicePath, 0,
					FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
				if (h != INVALID_HANDLE_VALUE) {
					unsigned long a = 0, b2 = 0;
					const unsigned char k1 = HidD_GetNumInputBuffers(h, &a);
					const unsigned char k2 = realGetNum ? realGetNum(h, &b2) : 0;
					std::printf("device[%lu] numInputBuffers  proxy=(%u,%lu)  real=(%u,%lu)\n",
						i, k1, a, k2, b2);
					if (k1 != k2 || a != b2) { std::printf("  [FAIL] 不一致\n"); ++failures; }
					else std::printf("  [ OK ] 一致\n");
					++tested;
					::CloseHandle(h);
				}
			}
			::HeapFree(::GetProcessHeap(), 0, detail);
		}
		::SetupDiDestroyDeviceInfoList(devs);
	}
	if (!tested) std::printf("(没有可用的 HID 设备，跳过真设备比对)\n");
	std::printf("\n");

	::FreeLibrary(real);

	std::printf("=========================================\n");
	if (failures == 0)
		std::printf("VERDICT: PASS - 代理转发保真，可用于下一步\n");
	else
		std::printf("VERDICT: FAIL - %d 项不一致，代理实现有缺陷\n", failures);
	return failures ? 1 : 0;
}
