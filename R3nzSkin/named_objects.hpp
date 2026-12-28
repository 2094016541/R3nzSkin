#pragma once

// ============================================================================
//  R4（降低封号概率研究）：命名内核对象的单一定义处。
// ============================================================================
//
//  背景：旧版三个命名对象全部带品牌可读名，任何能枚举对象目录的进程
//  （NtQueryDirectoryObject / NtOpenEvent / NtOpenMutant）都能直接读到
//  "R3nzSkin"，与进程名/模块名一起构成易命中的静态指纹：
//
//    · 就绪事件      R3nzSkin_Ready_v1            （会话命名空间，无 Local\ 前缀）
//    · worker 互斥体 Local\R3nzSkin.Worker.<pid>
//    · 代理 attach   Local\R3nzProxyAttach_<pid>
//
//  R4 只做一件事：把三个名字换成**中性但依然可预测**的前缀，保留 <pid> 后缀
//  与创建语义。**不**改用随机 GUID / 随机名来躲避枚举 —— 那属于反检测，
//  超出本分支红线（见 docs/分支-research-ban-risk-reduction/06 §七）。
//
//  设计约束：
//   1. 单一定义处：三个名字只在本文件出现，读/写方一律引用常量，避免多处
//      硬编码造成改一半的静默失效（那会让 attach/就绪检测脚本永远等不到）。
//   2. 命名空间语义一字不改：就绪事件仍在会话命名空间（不加 Local\），
//      worker 互斥体与 attach 事件仍带 Local\ 前缀。R4 不修正这个历史不一致，
//      因为那会同时改变跨会话可见性，不再是单变量。
//   3. 只用 kernel32（GetCurrentProcessId / lstrcpynW 系列），可在 DllMain
//      （加载器锁内）安全调用；不分配堆、不用 CRT 静态初始化。
//
//  回滚：恢复三个常量文本即可（其余代码不变），或
//        git restore R3nzSkin/R3nzSkin.cpp tools/proxy/hid_proxy.cpp \
//                    R3nzSkin/named_objects.hpp
//        然后重跑 tools/proxy/build_proxy_full.bat。注意旧名与新名的 DLL 不能
//        混用：attach 检测脚本读的是同一个常量来源（见 tools/diagnostics/）。
// ============================================================================

#include <Windows.h>

namespace r3nz_named {

	// 就绪事件（R3nzSkinSignalReady 置位；外部工具等待"初始化完成"）。
	// 会话命名空间：与旧名一致，不加 Local\ 前缀。
	inline constexpr wchar_t kReadyEventName[] = L"HidExt_Ready_v1";

	// 跨模块实例去重互斥体前缀（后接本进程十进制 pid）。
	inline constexpr wchar_t kWorkerMutexPrefix[] = L"Local\\HidExt.Worker.";

	// 代理 attach 事件前缀（后接本进程十进制 pid）。
	inline constexpr wchar_t kAttachEventPrefix[] = L"Local\\HidExt.Attach_";

	// 把 base + 本进程 pid 写进 dst（base 必须自带分隔符，如 '.' 或 '_'）。
	// 返回写入的字符数（不含结尾 NUL）；截断时保证 dst 有 NUL 结尾。
	// 与旧版手写循环等价：十进制、无前导零、不补位。
	inline int make_pid_name(wchar_t* dst, int cap, const wchar_t* base) noexcept
	{
		if (!dst || cap <= 0 || !base) return 0;
		int n = 0;
		while (base[n] && n < cap - 1) { dst[n] = base[n]; ++n; }

		wchar_t digits[12]{};
		int k = 0;
		DWORD v = ::GetCurrentProcessId();
		do { digits[k++] = static_cast<wchar_t>(L'0' + (v % 10)); v /= 10; } while (v);
		while (k > 0 && n < cap - 1) dst[n++] = digits[--k];

		dst[n] = 0;
		return n;
	}

} // namespace r3nz_named
