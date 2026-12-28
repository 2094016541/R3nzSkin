#pragma once

// 极小心跳日志：把"走到哪一步"同时写进多个位置。
//
// 【为什么需要它】
// 2026-12-04 12:14 的真机复测里，注入器在装钩后 2000ms 内探测超时、
// 两种钩子都没触发、`EnumProcessModulesEx` 又被 ACE 拒绝（Win32=5），
// 结果 **DLL 侧一条证据都没有**（r3nz_sig.log 未生成）。
//
// 【2026-12-05 第二次修正：必须写多处】
// 真机反复出现"日志文件根本不存在"，排查后发现两个成因：
//   1. `GetTempPathW()` 返回的是**宿主进程**的 TEMP。游戏若从一个被改过
//      TEMP 的终端（例如 DSH 会话，TEMP=...\Temp\dsh-XXXX）拉起，
//      日志就落进那个子目录，按老文档的 TEMP 根路径去找必然找不到。
//   2. 那个 dsh-XXXX 目录会随会话结束被清理，历史证据直接消失
//      （pid=16116 那次日志就是这么丢的）。
//
// 现在每次打点同时写三处，任一处可用即可取到证据：
//   · %TEMP%\r3nz_dll.log                      —— 常规
//   · %LOCALAPPDATA%\Temp\r3nz_dll.log         —— TEMP 被重定向时的真实位置
//   · <本 DLL 所在目录>\r3nz_dll.log            —— 跟着游戏目录走，不会被清理
//
// 【约束】本头文件的函数必须能在 DllMain（加载器锁内）安全调用：
//   · 只用 kernel32 裸 API（CreateFileW / WriteFile / CloseHandle）
//   · 不用 CRT（不用 fopen / std::string / std::fopen）
//   · 不分配堆、不做格式化以外的计算
//   · 任何失败都静默返回，绝不影响宿主
//
// 【用法】只在关键节点打点，不要放进热路径（每次调用要开关最多 3 个文件）。

#include <Windows.h>
#include <cstddef>

namespace r3nz_hb {

	// 有界追加：目标容量不足时截断并保证结尾 NUL。
	// 原实现直接 lstrcatW：GetTempPath / GetEnvironmentVariable 返回的路径
	// 接近 MAX_PATH(260) 时会写越界到相邻字段。这里统一走有界版本。
	inline void append_bounded(wchar_t* dst, std::size_t cap, const wchar_t* suffix) noexcept
	{
		if (!dst || !suffix || cap == 0) return;
		std::size_t len{ 0 };
		while (len < cap && dst[len]) ++len;
		if (len >= cap) return;
		while (*suffix && len + 1 < cap)
			dst[len++] = *suffix++;
		dst[len] = 0;
	}

	// 目标路径在首次调用时解析一次（三处），之后复用。
	// 用 InterlockedCompareExchange 做无锁一次初始化：多线程同时首次打点也不会重复解析。
	struct paths_t {
		wchar_t tmp[MAX_PATH]{};
		wchar_t local[MAX_PATH]{};
		wchar_t beside[MAX_PATH]{};
		bool    hasTmp{ false };
		bool    hasLocal{ false };
		bool    hasBeside{ false };
		// 【2026-12-05】初始化完成标志。
		// 原实现用 CAS 抢到锁的线程填字段，抢不到的线程立刻返回 p ——
		// 此时 p 可能只填了一半（例如 hasTmp 已置 true 但 tmp 还是空串），
		// 调用方就会拿空路径去 CreateFileW。这里要求"填完才置 ready"，
		// 未 ready 时调用方直接放弃本次打点（宁可丢一两行日志，也不用半初始化的路径）。
		volatile LONG ready{ 0 };
	};

	inline paths_t& paths() noexcept
	{
		static paths_t p{};
		static volatile LONG init{ 0 };

		if (::InterlockedCompareExchange(&init, 1, 0) != 0) {
			// 别人正在/已经初始化。只在 ready 后才返回可用路径。
			// 未 ready 时返回空对象（三个开关全假），log() 会静默跳过 ——
			// 宁可丢一两行日志，也不用半初始化的路径去 CreateFileW。
			//
			// 这里用 InterlockedOr(&ready, 0) 做一次原子读：
			// 它在读的同时写回 0，等价于带完整屏障的读取，
			// 且不依赖 volatile 在优化下的可见性语义。
			if (::InterlockedOr(&p.ready, 0) == 0) {
				static paths_t empty{};
				return empty;
			}
			return p;
		}

		// 1) %TEMP%
		wchar_t tmp[MAX_PATH]{};
		if (::GetTempPathW(MAX_PATH, tmp) > 0) {
			::lstrcpynW(p.tmp, tmp, MAX_PATH);
			append_bounded(p.tmp, MAX_PATH, L"r3nz_dll.log");
			p.hasTmp = true;
		}

		// 2) %LOCALAPPDATA%\Temp
		wchar_t local[MAX_PATH]{};
		if (::GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) > 0 && local[0]) {
			::lstrcpynW(p.local, local, MAX_PATH);
			append_bounded(p.local, MAX_PATH, L"\\Temp\\r3nz_dll.log");
			p.hasLocal = true;
		}

		// 3) 本 DLL 所在目录（GetModuleFileNameW 用本模块句柄拿自己的路径）
		wchar_t self[MAX_PATH]{};
		HMODULE hSelf{ nullptr };
		if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
			| GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&paths), &hSelf) && hSelf) {
			if (::GetModuleFileNameW(hSelf, self, MAX_PATH) > 0) {
				// 截到最后一个反斜杠
				int cut{ -1 };
				for (int i{ 0 }; self[i]; ++i)
					if (self[i] == L'\\') cut = i;
				if (cut > 0) {
					self[cut + 1] = 0;
					::lstrcpynW(p.beside, self, MAX_PATH);
					append_bounded(p.beside, MAX_PATH, L"r3nz_dll.log");
					p.hasBeside = true;
				}
			}
		}

		// 全部字段填完才公开 ready，供并发调用者安全读取。
		::InterlockedExchange(&p.ready, 1);
		return p;
	}

	inline void write_one(const wchar_t* path, const char* buf, int len) noexcept
	{
		if (!path || !path[0])
			return;

		const auto h{ ::CreateFileW(path,
			FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
			nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr) };
		if (h == INVALID_HANDLE_VALUE)
			return;

		DWORD written{ 0 };
		::WriteFile(h, buf, static_cast<DWORD>(len), &written, nullptr);
		::CloseHandle(h);
	}

	// 把一行动点写到全部可用位置。
	inline void log(const char* tag, const char* detail = nullptr) noexcept
	{
		if (!tag)
			return;

		// 时间戳：用 GetLocalTime，不碰 CRT 的 time()/localtime()
		SYSTEMTIME st{};
		::GetLocalTime(&st);

		char buf[640]{};
		int  len{ 0 };

		const auto append = [&](const char* s) noexcept {
			if (!s) return;
			while (*s && len < static_cast<int>(sizeof(buf)) - 1)
				buf[len++] = *s++;
		};
		const auto appendNum = [&](unsigned v, int width) noexcept {
			char t[16]{};
			int  k{ 0 };
			if (v == 0) t[k++] = '0';
			while (v) { t[k++] = static_cast<char>('0' + v % 10); v /= 10; }
			for (int p{ 0 }; p < width - k; ++p) append("0");
			while (k > 0) { char c = t[--k]; buf[len++] = c; }
		};

		appendNum(st.wHour, 2);   append(":");
		appendNum(st.wMinute, 2); append(":");
		appendNum(st.wSecond, 2); append(".");
		appendNum(st.wMilliseconds, 3);
		append("  pid=");
		appendNum(::GetCurrentProcessId(), 1);
		append("  tid=");
		appendNum(::GetCurrentThreadId(), 1);
		append("  ");
		append(tag);
		if (detail) { append("  "); append(detail); }
		append("\r\n");

		// ================================================================
		// 【2026-12-10 卡顿修复】写入节流。
		//
		// 渲染线程每帧都会打日志：list probe 每次进入判定块打两条、
		// init 每次触发打一条。而日志按顺序落在 %TEMP% / 本地 Temp /
		// **DLL 所在目录（也就是游戏 Game 目录）**。
		//
		// 游戏目录的写入会被安全软件与平台完整性组件实时扫描，
		// 于是"每帧一条日志"实际是"每帧等一次扫描"。
		//
		// 真机日志实测（pid=30704）：107 秒内 184 帧，与 184 组
		// "render: list probe" 一一对应，帧率约 1.7 fps。
		// 换肤逻辑本身在英雄列表为空时不做任何遍历，卡顿全部来自这里。
		//
		// 按 (tag, detail) 节流：同一内容在 kThrottleMs 内只写一次。
		// 用 4 槽环形表而不是"只记上一条"，是因为会有两条不同内容
		// 交替出现（ok=0 与 installed=0），单槽去重会被完全绕过。
		// 数值在变的日志（idx 递增等）detail 不同，不会被吞掉。
		//
		// 并发说明：多线程可能同时进这里，Slot 是 8 字节 POD，读写不会
		// 撕裂；最坏结果是偶尔多写一条日志，不影响正确性。
		// ================================================================
		{
			static constexpr ::DWORD kThrottleMs{ 500 };
			struct Slot { unsigned hash; ::DWORD tick; };
			static Slot slots[4]{};

			unsigned h{ 2166136261u };
			for (const char* s{ tag }; s && *s; ++s)
				h = (h ^ static_cast<unsigned char>(*s)) * 16777619u;
			for (const char* s{ detail }; s && *s; ++s)
				h = (h ^ static_cast<unsigned char>(*s)) * 16777619u;

			const auto nowTick{ ::GetTickCount() };

			Slot* victim{ nullptr };
			for (auto& s : slots) {
				if (s.hash == h) {
					if ((nowTick - s.tick) < kThrottleMs)
						return;              // 节流窗口内已写过同样的内容
					victim = &s;
					break;
				}
			}
			if (!victim) {
				for (auto& s : slots) {
					if (s.hash == 0) { victim = &s; break; }
					if (!victim || s.tick < victim->tick)
						victim = &s;
				}
			}
			if (victim) { victim->hash = h; victim->tick = nowTick; }
		}

		const auto& p{ paths() };

		// 【2026-12-05】三个落点可能**指向同一个文件**，必须去重。
		//
		// 实测：本机 %TEMP% 与 %LOCALAPPDATA%\Temp 是同一个目录，
		// 于是 p.tmp 与 p.local 完全相同，同一行被写了两次 ——
		// 真机日志里 174 行 = 87 条唯一行 × 2，看起来像"重复初始化"，
		// 实际只是重复写盘，会误导排查。
		//
		// 用指针相等做判重：同一目录拼出的路径字符串必然一致。
		const wchar_t* written[3]{ nullptr, nullptr, nullptr };
		int writtenCount{ 0 };

		const auto emit = [&](const wchar_t* path, bool enabled) noexcept {
			if (!enabled || !path || !path[0])
				return;
			for (int i{ 0 }; i < writtenCount; ++i) {
				if (::lstrcmpW(written[i], path) == 0)
					return;          // 已经写过这个文件
			}
			if (writtenCount < 3)
				written[writtenCount++] = path;
			write_one(path, buf, len);
		};

		emit(p.tmp, p.hasTmp);
		emit(p.local, p.hasLocal);
		emit(p.beside, p.hasBeside);
	}

	// 【2026-12-06 清理】diag_requested() 已删除。
	//
	// 它曾是"只有放了 r3nz_diag_only 才跑 Search(false)"的开关，但那版逻辑
	// 造成过一次真实回归：runtime 组从此一次都没被扫描，SIG_PLAYER 的
	// resolved/offset 永远为 0，换肤完全失效。
	// 现在 Search(false) 由 DllAttach 无条件调用，且内部只扫一轮（见
	// memory.cpp 的 maxAttempts），既拿得到偏移也不产生卡顿，不再需要这个门控。
	// 诊断模式本身仍由 R3nzSkin.cpp 里的 r3nz_diag_only 分支提供。

	// 带十进制数值的打点，用于"第 N 轮""耗时 M 毫秒"这类进度证据。
	inline void logv(const char* tag, const char* label, long long v) noexcept
	{
		char num[24]{};
		int  k{ 0 };
		bool neg{ v < 0 };
		unsigned long long u{ neg ? static_cast<unsigned long long>(-v)
		                          : static_cast<unsigned long long>(v) };
		if (u == 0) num[k++] = '0';
		while (u) { num[k++] = static_cast<char>('0' + u % 10ull); u /= 10ull; }
		if (neg) num[k++] = '-';

		char detail[96]{};
		int  d{ 0 };
		if (label) { while (*label && d < 40) detail[d++] = *label++; }
		detail[d++] = '=';
		while (k > 0) detail[d++] = num[--k];

		log(tag, detail);
	}

} // namespace r3nz_hb
