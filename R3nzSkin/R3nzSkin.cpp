#pragma warning(disable : 6387 4715)

#include <Windows.h>
#include <clocale>
#include <chrono>
#include <cstring>
#include <thread>

#include "CheatManager.hpp"

#include "Config.hpp"
#include "Hooks.hpp"
#include "Memory.hpp"

#include "SDK/GameState.hpp"

#include "heartbeat.hpp"
#include "named_objects.hpp"
#include "config_paths.hpp"
#include "export_names.hpp"
#include "version.hpp"

// 原由 hook_entry.cpp 提供（C 链接）；该文件已于 2026-12-07 随注入架构一起删除
//
// 【2026-12-04 代理合并】代理模式下不再编译 hook_entry.cpp（已删除）——那条路径靠
// SetWindowsHookEx，代理不需要它，而且它会把 R3nzSkinHookProc 等名字
// 带进导出表，白白扩大在游戏进程里的可见面。
// 但 R3nzSkinSignalReady 的语义（"初始化完成"事件）仍然有用，
// 因此这里就地给一份等价实现。
// 【R4】事件名取 R3nzSkin/named_objects.hpp 的 kReadyEventName（HidExt_Ready_v1）。
// 【R11】默认不创建这个命名事件；仅显式设置 R3NZSKIN_READY_EVENT=1 时创建并置位
// （外部探针/自动化等待就绪时才需要，见 config_paths.hpp 的 kEnvReadyEvent）。
#ifdef R3NZSKIN_AS_PROXY
static void R3nzSkinSignalReady()
{
	if (!r3nz_config_path::env_flag_set(r3nz_config_path::kEnvReadyEvent)) {
		r3nz_hb::log("SignalReady skipped (ready event disabled by default)");
		return;
	}
	r3nz_hb::log("SignalReady (proxy mode)");
	const HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, r3nz_named::kReadyEventName);
	if (ev) {
		::SetEvent(ev);
		::CloseHandle(ev);
	}
}
#else
extern "C" __declspec(dllimport) void __cdecl R3nzSkinSignalReady();
#endif

bool WINAPI HideThread(const HANDLE hThread) noexcept
{
	__try {
		using FnSetInformationThread = NTSTATUS(NTAPI*)(HANDLE ThreadHandle, UINT ThreadInformationClass, PVOID ThreadInformation, ULONG ThreadInformationLength);
		const auto NtSetInformationThread{ reinterpret_cast<FnSetInformationThread>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtSetInformationThread")) };

		if (!NtSetInformationThread)
			return false;

		if (const auto status{ NtSetInformationThread(hThread, 0x11u, nullptr, 0ul) }; status == 0x00000000)
			return true;
	} __except (TRUE) {
		return false;
	}
	return false;
}

// ===========================================================================
// 【2026-12-08 新增】把宿主客户端的版本号写进日志
// ===========================================================================
//
// 为什么必须做这件事（这是本轮"适配新版本"最基础的缺口）：
//
//   2026-12-08 12:23 国服从 16.23.843.7614 更新到 16.23.844.8884。
//   但此前所有日志**都不带版本号**，于是"这次运行是哪个版本"只能靠人工
//   比对文件时间戳去猜。排查时因此产生过真实的歧义：手上有一份
//   `off=0x3648` 的成功日志，却无法证明它跑在更新前还是更新后。
//
//   适配新版本的第一件事不是改偏移，而是让证据能自己说明来源。
//
// 实现：读 exe 同目录的 code-metadata.json（游戏更新时由启动器写入）：
//       { "version": "16.23.8448884+branch.releases-16-23.code.publictencent" }
//   只用 kernel32（CreateFileW / ReadFile），不引入 version.lib，
//   也不碰 CRT —— 与 heartbeat.hpp 的约束保持一致，可在 DllMain 之后安全调用。
//
// 任何一步失败都写 "unknown"，绝不因为读不到版本号影响正常流程。
static void LogHostVersion() noexcept
{
	wchar_t exe[MAX_PATH]{};
	if (::GetModuleFileNameW(nullptr, exe, MAX_PATH) == 0) {
		r3nz_hb::log("host version: unknown (GetModuleFileNameW failed)");
		return;
	}

	// 截到目录，拼 code-metadata.json
	wchar_t path[MAX_PATH]{};
	int cut{ -1 };
	for (int i{ 0 }; exe[i] && i < MAX_PATH - 1; ++i) {
		path[i] = exe[i];
		if (exe[i] == L'\\') cut = i;
	}
	if (cut <= 0) {
		r3nz_hb::log("host version: unknown (no directory separator)");
		return;
	}
	path[cut + 1] = 0;

	static const wchar_t kName[]{ L"code-metadata.json" };
	int at{ cut + 1 };
	for (int i{ 0 }; kName[i] && at < MAX_PATH - 1; ++i, ++at)
		path[at] = kName[i];
	path[at] = 0;

	const auto file{ ::CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr) };
	if (file == INVALID_HANDLE_VALUE) {
		r3nz_hb::log("host version: unknown (code-metadata.json not readable)");
		return;
	}

	char buf[256]{};
	DWORD got{ 0 };
	const auto ok{ ::ReadFile(file, buf, sizeof(buf) - 1, &got, nullptr) };
	::CloseHandle(file);
	if (!ok || got == 0) {
		r3nz_hb::log("host version: unknown (code-metadata.json empty)");
		return;
	}
	buf[got] = 0;

	// 从 "version"\s*:\s*"..." 里取版本串。不引 JSON 解析器：
	// 这个文件只有一个字段，朴素扫描足够，且出错也只是打不出版本号。
	const char* p{ std::strstr(buf, "\"version\"") };
	if (!p) {
		r3nz_hb::log("host version: unknown (no \"version\" key)");
		return;
	}
	p = std::strchr(p, ':');
	if (!p) {
		r3nz_hb::log("host version: unknown (malformed json)");
		return;
	}
	p = std::strchr(p, '"');
	if (!p) {
		r3nz_hb::log("host version: unknown (no opening quote)");
		return;
	}
	++p;
	const char* end{ std::strchr(p, '"') };
	if (!end || end <= p) {
		r3nz_hb::log("host version: unknown (no closing quote)");
		return;
	}

	char ver[128]{};
	const auto n{ static_cast<std::size_t>(end - p) };
	const auto take{ n < sizeof(ver) - 1 ? n : sizeof(ver) - 1 };
	std::memcpy(ver, p, take);
	ver[take] = 0;

	// 这一行是本轮适配的核心证据：以后任何一份日志都能自证跑在哪个客户端上。
	char line[192]{};
	wsprintfA(line, "version=%s", ver);
	r3nz_hb::log("host version", line);
}

__declspec(safebuffers) static void WINAPI DllAttach([[maybe_unused]] LPVOID lp) noexcept
{
	using namespace std::chrono_literals;

	r3nz_hb::log("DllAttach enter");

	// 【2026-12-08】先写宿主版本，再写其它任何东西。
	// 顺序很重要：这样每份日志的第一段就带着"这次跑在哪个客户端上"，
	// 不需要事后靠文件时间戳去反推 —— 那正是本轮适配开始时踩到的歧义。
	LogHostVersion();

	// 【2026-12-09 v1.1.0】同时写本插件的版本号。
	//
	// 与 LogHostVersion 是两个不同的东西，必须都记：
	//   host version  —— 游戏客户端版本（16.23.844.8884），用来判断"偏移该不该有效"
	//   mod version   —— 本插件版本（v1.1.0），用来判断"用户跑的是哪个发行版"
	// 只记前者时，用户报问题只能靠 DLL 哈希去认；只记后者时，无法定位
	// 是哪个客户端上出的问题。两条一起，任何一份日志都能自证来源。
	r3nz_hb::log("mod version", r3nz_version::kVersion);

	// locale 在这里设置，不在 DllMain：
	// DllMain 处于加载器锁内，setlocale 要拿 CRT locale 锁，容易死锁。
	// 工作线程已经脱离了加载器锁，可以安全调用。
	std::setlocale(LC_ALL, ".utf8");

	r3nz_hb::log("DllAttach setlocale ok");

	cheatManager.start();
	r3nz_hb::log("DllAttach cheatManager.start ok");
	if (HideThread(::GetCurrentThread()))
		cheatManager.logger->addLog("线程已隐藏!\n");

	// ========================================================================
	// 【2026-12-05】诊断模式：只扫描 + 写报告，**不挂钩、不渲染**
	//
	// 目的：在"一挂钩游戏就崩"的情况下，仍然能拿到特征码命中数据。
	// 因为换肤的下一步（补 15 条 SIG_*_CN）完全依赖一份真实对局的
	// r3nz_sig.log，而那份数据只能在进程内取。
	//
	// 触发方式：游戏目录下放一个名为 r3nz_diag_only 的空文件。
	// 这样同一个 DLL 既能做完整功能测试，也能做"零风险采样"。
	// ========================================================================
	{
		wchar_t self[MAX_PATH]{};
		HMODULE hSelf{ nullptr };
		static const int anchor{ 0 };
		bool diagOnly{ false };
		if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
			| GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&anchor), &hSelf) && hSelf
		    && ::GetModuleFileNameW(hSelf, self, MAX_PATH) > 0) {
			int cut{ -1 };
			for (int i{ 0 }; self[i]; ++i) if (self[i] == L'\\') cut = i;
			if (cut > 0) {
				self[cut + 1] = 0;
				wchar_t flag[MAX_PATH]{};
				::lstrcpynW(flag, self, MAX_PATH);
				::lstrcatW(flag, L"r3nz_diag_only");
				const auto attr{ ::GetFileAttributesW(flag) };
				diagOnly = (attr != INVALID_FILE_ATTRIBUTES);
			}
		}

		if (diagOnly) {
			r3nz_hb::log("DIAG-ONLY mode: skipping hooks and render entirely");
			// 等一会儿再扫，让游戏把对局对象建出来
			std::this_thread::sleep_for(20s);
			cheatManager.memory->Search(false);
			r3nz_hb::log("DIAG-ONLY: Search(false) done");
			cheatManager.memory->dumpSignatureReport();
			cheatManager.memory->dumpGameClientProbe("diag");
			r3nz_hb::log("DIAG-ONLY: reports written, thread parked");
			// 常驻但什么都不做，保证宿主不受影响
			while (cheatManager.cheatState)
				std::this_thread::sleep_for(500ms);
			return;
		}
	}

	// ========================================================================
	// 【2026-12-05 第二次修正】挂钩安装必须等游戏渲染器**初始化完成**
	//
	// 上一版把 install() 提到了 Search 之前，理由是"Search 会卡住线程"。
	// 那个理由本身没错，但代价是：install() 跑得太早，和游戏自己的
	// rr3dRenderLayer::InitDevice 重叠。真机事故（15:25:39）：
	//     39.296~39.363  我们的 self_hook 建临时 D3D11 设备
	//     39.336 前后    游戏 rr3dRenderLayer::InitDevice 正在跑
	//     39.562        游戏打出 "X3D: Focus Gained" 后日志直接结束
	// 在核显（Intel UHD，共用显存）上两套设备抢初始化，把游戏打挂。
	//
	// 结论：不能"越早越好"，要"等渲染器就绪再挂"。
	// 正确顺序：
	//   1. config 初始化（无依赖、快）
	//   2. 轻量轮询：等游戏的窗口出现且渲染器已初始化（最多等 90 秒）
	//   3. install() —— 此时游戏设备已稳定，我们的临时设备不会干扰它
	//   4. Search —— 有预算保护，最坏也会返回
	//
	// 这样既不会因为 Search 卡住而永远装不上挂钩，也不会和游戏抢初始化。
	// ========================================================================
	cheatManager.config->init();
	cheatManager.config->load();

	// 等游戏渲染器就绪。判据用"本进程有了足够大的可见顶层窗口" —— 它出现于
	// rr3dRenderLayer::InitDevice 创建完主交换链之后。
	// 不用特征码（国服是占位），也不读游戏内存（ACE 会拦）。
	//
	// 【注意】这个循环会让受控宿主（d3d11_host.exe 之类）等满 90 秒，
	// 因为它没有 640x480 以上的可见窗口。那属于测试环境差异，不是缺陷；
	// 真实游戏一启动就有主窗口，通常第一轮就能通过。
	{
		const auto pid{ ::GetCurrentProcessId() };
		bool ready{ false };
		for (int round{ 0 }; round < 30 && !ready; ++round) {   // 30 × 3s = 90s
			struct Ctx { DWORD pid; BOOL found; } ctx{ pid, FALSE };
			::EnumWindows([](HWND h, LPARAM lp) -> BOOL {
				auto* c{ reinterpret_cast<Ctx*>(lp) };
				DWORD wpid{ 0 };
				::GetWindowThreadProcessId(h, &wpid);
				if (wpid != c->pid) return TRUE;
				if (!::IsWindowVisible(h)) return TRUE;
				RECT r{};
				if (!::GetClientRect(h, &r)) return TRUE;
				// 游戏主窗口远大于这个阈值；过滤掉隐藏/微小辅助窗口
				if ((r.right - r.left) >= 640 && (r.bottom - r.top) >= 480) {
					c->found = TRUE;
					return FALSE;   // 停止枚举
				}
				return TRUE;
			}, reinterpret_cast<LPARAM>(&ctx));

			if (ctx.found) {
				ready = true;
				r3nz_hb::logv("DllAttach: game window ready, rounds", "n", round);
				break;
			}
			std::this_thread::sleep_for(3s);
		}
		if (!ready)
			r3nz_hb::log("DllAttach: no game window after 90s, installing hooks anyway");
	}
	r3nz_hb::log("DllAttach: proceeding to install hooks");

	cheatManager.hooks->install();
	r3nz_hb::log("DllAttach: hooks installed");

	// 现在再做特征码扫描。Search 内部已有整体预算（kBudgetMs），
	// 保证最坏情况也会返回，不会再把线程永久卡住。
	// 【2026-12-19】这行日志原先打在 config/等窗口/hooks 之前，容易让人误以为
	// 卡在 Search(true)；移到真正调用 Search(true) 的前一行（见 docs/44）。
	r3nz_hb::log("DllAttach before Search(true)");
	cheatManager.memory->Search(true);
	r3nz_hb::log("DllAttach after Search(true)");

	// 【2026-12-05】不论 client 找到没有，都强制再跑一次 Search(false)，
	// 让报告反映 14 条 runtime 特征码的真实命中情况。
	// Search(true) 只搜 gameClientSig（1 条），Search(false) 才搜 runtime 组；
	// 而后者原本只在 client 找到后才调用，client 一空这 14 条就一次没跑过。
	// 这一步只影响诊断数据，不改运行时行为。
	// 【2026-12-05 回归修复】这里必须跑 Search(false)。
	//
	// 上一轮把它改成"只有 r3nz_diag_only 才跑"，本意是省掉 25 秒卡顿。
	// 但 Search(false) 同时是 **14 条 runtime 特征码唯一的扫描入口**：
	// 少了它，SIG_PLAYER 的 resolved 永远是 0、offset 永远是 0，
	// localPlayer 永远为 null，换肤完全失效 —— 这就是本轮报告里
	// "SIG_PLAYER hits=1 但 resolved=0" 的来源（hits 是导出时现场重扫的，
	// resolved 才是扫描结果）。
	//
	// 卡顿与扫描是两件事，真正的成因是 RETRY_MAX=8 轮重试。
	// 现在 Search(false) 内部只扫一轮（见 memory.cpp 的 maxAttempts），
	// 实测 1~3 秒完成，既拿回偏移也不会再有那阵卡顿。
	cheatManager.memory->Search(false);
	r3nz_hb::log("DllAttach after Search(false)");

	cheatManager.memory->dumpSignatureReport();
	r3nz_hb::log("DllAttach signature report written (after first pass)");

	// 【2026-12-03】原写法是 while(true) 无限等待，在非游戏进程里会：
	//   · 每 1 秒重扫一次，永不退出（真实游戏里也没问题，但无法降级）
	//   · 若 client 是野指针，读 client->game_state 会直接 0xc0000005 崩掉宿主
	// 改为：有上限重试 + 每次解引用前判空。超限就放弃初始化并优雅退出线程，
	// 绝不拖死宿主进程（宿主可能是被注入的任意进程，不只是游戏）。
	//
	// 【2026-12-04 真机诊断修正（关键）】
	// 原写法在 client 为空时每轮调 Search(true)，而单次 Search 内部是
	// RETRY_MAX=8 轮 × (全模块扫描 + 2s sleep)，实测耗时 17.7 秒。
	// 国服特征码失效时 client 一直为空，于是 60 秒窗口里只够跑 3~4 次 Search，
	// 逻辑上"等 60 秒"，实际是"被扫描吃掉了 60 秒"，永远等不到对局加载完成。
	//
	// 现在拆成两段：
	//   A. 每 3 秒调一次**轻量** refresh_client()，只读已解析的 GameClient 槽位，
	//      不重扫特征码。这是对局内它能变有效的唯一来源。
	//   B. 若在 A 期间解锁了 GameClient 偏移（拿到地址），再补一次完整 Search(true)。
	// 这样等待循环本身极轻，60 秒真的是在"等"，不是"在扫"。
	// 【2026-12-05 第二次修正：采样窗口】
	// 上一版 20 轮 × 3s = 60 秒，实测不够：DllAttach 在**游戏进程启动那一刻**就跑了，
	// 而用户从加载界面进入对局通常要 1-3 分钟。60 秒窗口里 game_state 始终是 0。
	// 真机证据：t3 与 t20 两份快照字节数完全相同（3445），值分布也一致
	// （0×228、1×31、5×6），说明这 66 秒内状态没有任何变化。
	//
	// 改为 200 轮 × 3s = 10 分钟，并且每 20 轮（60 秒）写一份带序号的探针快照。
	// 10 分钟内总有一个快照落在"对局进行中"，那个快照里 +0C==2 的槽位就是 GameClient。
	//
	// 代价：探针每 60 秒扫一遍全模块（约 1-2 秒 CPU）。
	// 这是纯诊断代码，正式版会移除，可接受。
	// 渲染挂钩与配置已在 Search **之前**完成（见上方 "hooks installed BEFORE"）。
	// 两处若都保留，hooks->install() 会被调用两次：
	// install_swapchain_hooks() 里 resolved 标志能挡住第二次改写，
	// 但 Hooks::install 里的 swap_chain_vmt 会重建，且 logger 会重复刷一遍。
	// 所以这里只留下等待循环与运行时补充搜索，不再重复初始化。

	constexpr int kMaxWaitRounds{ 30 };    // 30 × 3s = 90 秒
	int waitedRounds{ 0 };
	while (waitedRounds < kMaxWaitRounds) {
		std::this_thread::sleep_for(3s);
		++waitedRounds;

		// A. 轻量刷新：只读槽位，不扫特征码。
		//
		// 【2026-12-05 关键修复】原来这里只调 refresh_client()，它**只刷新 client**。
		// 而 SIG_PLAYER 命中的是一个全局槽位，槽位内容要等对局开始才非空；
		// localPlayer 只在 update(false) 里赋值，那条路只有 Search(false) 会走。
		// 于是整局 localPlayer 都是 null，皮肤完全没反应 —— 真机 19:40 那局就是。
		// 现在同时重读 Player / heroList / minionList / turretList。
		cheatManager.memory->refresh_client();
		cheatManager.memory->refresh_runtime_pointers();

		// 一旦拿不到 client 但已经拿到 player，就说明是"只缺 GameClient 这条码"
		// 而不是"对局还没开始"。此时继续空等 90 秒没有意义 —— 因为换肤
		// （自己 + 小兵 + 防御塔 + 野怪）根本不经过 GameClient。
		if (!cheatManager.memory->client && cheatManager.memory->localPlayer) {
			r3nz_hb::log("wait loop: player available without GameClient, leaving wait early");
			break;
		}

		// 每 20 轮（60 秒）写一份探针快照 + 重写主报告。
		// 快照序号 k1..k10，便于事后按时间顺序比对。
		if (waitedRounds % 20 == 0) {
			const int seq{ waitedRounds / 20 };          // 1..10
			char label[16]{};
			// 手工构造 "k<seq>"，避免 snprintf 在 /MT 下的额外依赖
			label[0] = 'k';
			if (seq >= 10) { label[1] = (char)('0' + seq / 10); label[2] = (char)('0' + seq % 10); }
			else           { label[1] = (char)('0' + seq); }
			cheatManager.memory->dumpGameClientProbe(label);
			cheatManager.memory->dumpSignatureReport();
			r3nz_hb::log(waitedRounds == 20
				? "probe snapshot k1 written (60s)"
				: "probe snapshot written (interval)");
		}

		if (!cheatManager.memory->client) {
			if ((waitedRounds % 5) == 0) {
				// 每 15 秒记一次，便于从心跳判断"还在等"还是"已放弃"
				r3nz_hb::log("wait loop: client still null");
			}
			continue;
		}

		// client 非空不等于可用：特征码失效时它可能指向无效地址。
		// 这里只读 game_state，若上层已判空则该字段可安全读取；
		// 但为稳妥起见，先确认 client 指针落在合理范围内再读。
		const auto clientAddr{ reinterpret_cast<std::uintptr_t>(cheatManager.memory->client) };
		const auto baseAddr{ cheatManager.memory->base };
		if (baseAddr == 0 || clientAddr < baseAddr) {
			// 明显不合理（低于模块基址），视为无效，继续重试
			cheatManager.memory->client = nullptr;
			continue;
		}

		if (cheatManager.memory->client->game_state == GGameState_s::Running) {
			r3nz_hb::log("wait loop: game_state Running");
			break;
		}
	}

	// ========================================================================
	// 【2026-12-05 关键修复】未找到 GameClient 时也必须安装渲染挂钩
	//
	// 原实现在这里直接 return，导致：
	//     client 找不到  ->  return  ->  hooks->install() 从未执行
	//     ->  没有 Present 挂钩  ->  没有 ImGui  ->  Insert 按了没反应
	//
	// 但"找到 GameClient"与"能不能画菜单"是两件独立的事：
	//   · 画菜单  只需要 D3D 交换链（Hooks::install 现在能自建）
	//   · 下发皮肤 才需要 GameClient / 英雄列表
	//
	// 所以这里改为：记录失败原因，但**继续往下执行**配置加载与挂钩安装。
	// 菜单能出来；换肤功能因缺少偏移而静默跳过（render() 里已做分层）。
	// 这样用户至少能看到状态、知道卡在哪，而不是一片死寂。
	// ========================================================================
	const bool haveClient{ cheatManager.memory->client
		&& cheatManager.memory->client->game_state == GGameState_s::Running };

	if (!haveClient) {
		{
			const auto off{ offsets::global::GameClient };
			r3nz_hb::log(off == 0
				? "DllAttach: GameClient offset NOT resolved (signature miss)"
				: "DllAttach: GameClient offset resolved but game_state != Running");
		}
		cheatManager.logger->addLog(
			"未能找到 GameClient（特征码未命中）。\n"
			"继续安装渲染挂钩 —— 菜单可以显示，但换肤下发会被跳过。\n");
		cheatManager.memory->dumpSignatureReport();
		r3nz_hb::log("DllAttach signature report written (no-client path)");
	} else {
		cheatManager.logger->addLog("已找到 GameClient!\n");
		r3nz_hb::log("DllAttach GameClient found, entering runtime search");

		std::this_thread::sleep_for(500ms);
		cheatManager.memory->Search(false);
		cheatManager.logger->addLog("所有偏移已解析!\n");

		// P4：把进程内扫描结果导出到磁盘，供离线分析。
		// 这是"外部读不到内存"之后唯一能拿到特征码命中情况的手段。
		cheatManager.memory->dumpSignatureReport();
		cheatManager.logger->addLog("特征码报告已写出!\n");

		std::this_thread::sleep_for(500ms);
	}

	// 【注意】配置加载与挂钩安装已在等待循环**之前**完成
	// （见上方 "hooks installed EARLY"）。此处只做运行时偏移的补充搜索。
	r3nz_hb::log(haveClient
		? "DllAttach hooks already installed (full, client found)"
		: "DllAttach hooks already installed (render-only, no GameClient)");

	// 握手：告诉注入器"初始化完成"，而不是仅"挂钩成功"
	R3nzSkinSignalReady();

	// 常驻：保持 DLL 存活，直到宿主进程自行退出。
	//
	// 【2026-12-03】原写法在 cheatState 变 false 后调用 ::ExitProcess(0u)。
	// 本 DLL 是注入进**宿主进程**的，ExitProcess 会直接杀掉宿主——
	// 在游戏里就是"关掉菜单 -> 游戏退出"，这是不可接受的。
	// 改为：仅让工作线程返回，绝不调用 ExitProcess。
	// DLL 会随宿主进程退出而自然卸载。
	while (cheatManager.cheatState)
		std::this_thread::sleep_for(250ms);

	cheatManager.logger->addLog("工作线程退出（DLL 仍驻留）。\n");
}

// 本 DLL 被加载时处于哪种场景：
//   1) 注入器为了拿到 hmod 而 LoadLibrary 到它自己进程 —— 只取句柄，不能初始化
//   2) 被 SetWindowsHookEx 映射进游戏进程，由 R3nzSkinHookProc 首次调用触发
//
// 若在场景 1 也启动 DllAttach，那个线程会在注入器进程里跑 Search()，
// 找不到 game_state 就无限重试，最后 ExitProcess 把注入器自己杀掉。
// 因此 DllMain 不再启动任何线程，初始化只由 HidExtStartWorker 发起。

// 供 SetWindowsHookEx 路径调用：由回调首次触发时起工作线程。
// 必须是 C 链接且导出，否则 GetProcAddress 找不到。
//
// 用 CreateThread 而不是 _beginthreadex：
//   本函数运行在游戏线程的钩子回调里。_beginthreadex 会触碰 CRT 的
//   线程局部存储与初始化表，属于"在加载器锁/回调上下文里做重活"，
//   实测会让目标线程的消息处理卡住。CreateThread 只走 kernel32。
//   工作线程内部再按需使用 C++ 运行时即可（那时已脱离回调上下文）。
//
// 【2026-12-04 双路径去重】现在有两条路可能拉起工作线程：
//   A. 钩子路径：R3nzSkinHookProc 首次被系统回调 → 调本函数
//   B. 代理路径：hid.dll 代理的 payload_thread → 调本函数
// 两条都可能到达。若不去重，DllAttach 会跑两份：两份特征码扫描、两份 VMT 钩子、
// 两份 ImGui，直接导致崩溃或界面重影。
// 用 InterlockedCompareExchange 做无锁 CAS：谁先到谁启动，后到的直接返回。
// 注意：R3nzSkinHookProc 里本来就有一层同样的 CAS（g_started），两层不冲突——
// 那一层防的是"钩子被高频调用"，这一层防的是"两条路径同时到达"。
static volatile LONG g_worker_started = 0;

// 【R13】导出名取自 R3nzSkin/export_names.hpp 的 kWorkerExportName（HidExtStartWorker）。
// 只改导出名/调用名，函数体、调用约定、导出总数 46 不变。
extern "C" __declspec(dllexport) void __cdecl HidExtStartWorker()
{
	if (::InterlockedCompareExchange(&g_worker_started, 1, 0) != 0) {
		r3nz_hb::log("StartWorker dedup: worker already started");
		return;
	}

	// 【2026-12-17 闪退修复】跨模块实例去重。
	//
	// issue #2（国服闪退）现场：同一个 pid 里出现兄弟 2 个 DllAttach
	// （tid 30592 与 27520，间隔 4 秒），而且**没有**上面那条
	// "StartWorker dedup" 日志 —— 说明不是同一实例的 CAS 失效，而是
	// hid.dll 在进程里被加载了**两个模块实例**（两个路径/两份副本），
	// 每个实例各有自己的一份 g_worker_started，各自都通过了 CAS。
	//
	// 两个 worker 同时做 config / VMT 钩子 / D3D11 设备 / ImGui ——
	// 上面 519 行注释早写过这种后果："直接导致崩溃或界面重影"。
	//
	// 用按 PID 命名的互斥体拦住：同进程的两个实例必然撞同一个名字；
	// 不同进程 PID 不同，互不干扰（固定名字会挡住多开，不能用）。
	{
		wchar_t name[64]{};
		// 【R4】单一定义处：仍为 Local\HidExt.Worker.<十进制 pid>，不补零、不截断 pid。
		r3nz_named::make_pid_name(name, 64, r3nz_named::kWorkerMutexPrefix);

		// bInitialOwner=TRUE：谁先建谁拥有；后到者拿到 ERROR_ALREADY_EXISTS
		const HANDLE mtx{ ::CreateMutexW(nullptr, TRUE, name) };
		if (mtx && ::GetLastError() == ERROR_ALREADY_EXISTS) {
			r3nz_hb::log("StartWorker dedup: another hid.dll instance owns the worker");
			// 故意不 CloseHandle：保证第一个实例存活期间后续实例也拿不到
			return;
		}
		// 成功则也不 Close / 不 Release —— 持有到进程退出，自动回收
	}

	const HANDLE th = ::CreateThread(
		nullptr, 0u,
		reinterpret_cast<LPTHREAD_START_ROUTINE>(DllAttach),
		nullptr, 0u, nullptr);
	if (th)
		::CloseHandle(th);
}

// 【2026-12-04 代理合并】R3NZSKIN_AS_PROXY 定义时，本文件只贡献换肤主体，
// DllMain 由 tools/proxy/hid_proxy.cpp 提供（一个模块只能有一个 DllMain）。
// 整个定义必须让位 —— 注意 #ifndef 包的是**函数定义本身**，
// 不是函数体：只包函数体仍会导出同名符号，链接期照样 LNK2005。
#ifndef R3NZSKIN_AS_PROXY
__declspec(safebuffers) BOOL APIENTRY DllMain(const HMODULE hModule, const DWORD reason, [[maybe_unused]] LPVOID reserved)
{
	// 【2026-12-04】心跳放在**最前面**，且只记录 ATTACH/DETACH。
	// 这是判断"DLL 到底有没有被映射进游戏进程"的唯一进程内证据：
	// 注入器侧 EnumProcessModulesEx 被 ACE 拒绝（Win32=5），外部无法判断。
	// 注意：本调用处于加载器锁内，r3nz_hb::log 只用 kernel32，安全。
	if (reason == DLL_PROCESS_ATTACH || reason == DLL_PROCESS_DETACH) {
		r3nz_hb::log(reason == DLL_PROCESS_ATTACH
			? "DllMain PROCESS_ATTACH"
			: "DllMain PROCESS_DETACH");
	}

	DisableThreadLibraryCalls(hModule);

	if (reason != DLL_PROCESS_ATTACH)
		return FALSE;

	// DllMain 处于加载器锁内，只能做最轻的事。
	//
	// 已移除 std::setlocale(LC_ALL, ".utf8")：
	//   它要拿 CRT 的 locale 锁，而 CRT 初始化本身在加载器锁内，
	//   在钩子映射路径上调用会显著延长持锁时间，甚至死锁。
	//   实测表现就是装钩子后目标线程的 SendMessage 全部超时。
	//   locale 改到工作线程（DllAttach）里设置。
	//
	// 同样不在此处起线程：初始化由 R3nzSkinHookProc 首次被调用时
	// 经 HidExtStartWorker 发起。
	::CloseHandle(hModule);
	return TRUE;
}
#endif // !R3NZSKIN_AS_PROXY
