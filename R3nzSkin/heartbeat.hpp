#pragma once

// 极小心跳日志：把"走到哪一步"写进一个位置 —— 但只在显式诊断开关打开时。
//
// 【R1（降低封号概率研究）：默认静默，显式 opt-in，单一落点】
// 旧版每次打点无条件同时写三处（%TEMP%、%LOCALAPPDATA%\Temp、DLL 所在目录），
// 其中 DLL 所在目录在部署形态下就是游戏 Game 目录，会留下长期可见的文件痕迹。
// 现在改为：
//   · 默认（环境变量 R3NZSKIN_DIAG_LOG 未设置或不是精确的 "1"）直接返回：
//     不格式化、不解析路径、不 CreateFileW，不产生任何新文件；
//   · 只有用户显式设置 R3NZSKIN_DIAG_LOG=1 才写日志；
//   · 绝不把旧日志文件存在当作开启信号；
//   · 开启后只写单一位置 %TEMP%\r3nz_dll.log（进程 GetTempPathW）；
//     写失败就放弃，不再回退 %LOCALAPPDATA%\Temp，更不回退 DLL / 游戏目录。
// 开关定义在 diag_log.hpp（三个日志实现共用同一常量）。
//
// 【约束】本头文件的函数必须能在 DllMain（加载器锁内）安全调用：
//   · 只用 kernel32 裸 API（GetEnvironmentVariableW / GetTempPathW /
//     CreateFileW / WriteFile / CloseHandle）
//   · 不用 CRT（不用 fopen / std::string / std::fopen）
//   · 不分配堆、不做格式化以外的计算
//   · 任何失败都静默返回，绝不影响宿主
//
// 【用法】只在关键节点打点，不要放进热路径。

#include <Windows.h>
#include <cstddef>

#include "diag_log.hpp"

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

	// 目标路径在首次调用时解析一次（单一落点），之后复用。
	// 用 InterlockedCompareExchange 做无锁一次初始化：多线程同时首次打点也不会重复解析。
	struct paths_t {
		wchar_t tmp[MAX_PATH]{};
		bool    hasTmp{ false };
		// 初始化完成标志：填完才置 ready，避免调用方拿到半初始化的空路径。
		volatile LONG ready{ 0 };
	};

	inline paths_t& paths() noexcept
	{
		static paths_t p{};
		static volatile LONG init{ 0 };

		if (::InterlockedCompareExchange(&init, 1, 0) != 0) {
			if (::InterlockedOr(&p.ready, 0) == 0) {
				static paths_t empty{};
				return empty;
			}
			return p;
		}

		// R1：只解析一个位置 —— 进程 %TEMP%。不再解析 %LOCALAPPDATA%\Temp，
		// 也不再解析 DLL 所在目录（部署后即游戏 Game 目录），杜绝回退落盘。
		wchar_t tmp[MAX_PATH]{};
		if (::GetTempPathW(MAX_PATH, tmp) > 0) {
			::lstrcpynW(p.tmp, tmp, MAX_PATH);
			append_bounded(p.tmp, MAX_PATH, L"r3nz_dll.log");
			p.hasTmp = true;
		}

		// 字段填完才公开 ready，供并发调用者安全读取。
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

	// 把一行动点写到唯一位置（%TEMP%\r3nz_dll.log）；默认关闭时直接返回。
	inline void log(const char* tag, const char* detail = nullptr) noexcept
	{
		if (!tag)
			return;

		// R1：诊断写盘默认静默；只有显式 R3NZSKIN_DIAG_LOG=1 才继续。
		if (!r3nz_diag::log_enabled())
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

		// R1：单一落点，写失败也不回退其它目录。
		const auto& p{ paths() };
		if (p.hasTmp)
			write_one(p.tmp, buf, len);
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
