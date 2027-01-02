#pragma once

#include <Windows.h>
#include <cstdint>
#include <d3d11.h>

#include "Offsets.hpp"

#include "SDK/AIBaseCommon.hpp"
#include "SDK/AIHero.hpp"
#include "SDK/AITurret.hpp"
#include "SDK/AIMinionClient.hpp"
#include "SDK/ChampionManager.hpp"
#include "SDK/GameClient.hpp"
#include "SDK/ManagerTemplate.hpp"

class offset_signature {
public:
	std::vector<std::string> pattern;
	bool sub_base;
	bool read;
	bool relative;
	std::int32_t additional;
	std::uint64_t* offset;

	// A5: 该条目是否允许缺失。true 时找不到码只置位不阻塞其余条目，
	//     功能层使用前必须自行判空（如 Hooks::init 里的 if (player)）。
	bool optional{ false };

	// 运行时状态：这一条已经找过了（无论成功与否），避免重复扫描
	bool attempted{ false };
	bool resolved{ false };
};

class Memory {
public:
	void Search(bool gameClient = true);

	std::uintptr_t base;
	HWND window;

	GameClient* client;
	AIBaseCommon* localPlayer;
	ManagerTemplate<AIHero>* heroList;
	ManagerTemplate<AIMinionClient>* minionList;
	ManagerTemplate<AITurret>* turretList;
	ChampionManager* championManager;
	
	std::uintptr_t materialRegistry;
	IDXGISwapChain* swapChain;

	using translateString_t = const char* (__fastcall*)(const char*);

	translateString_t translateString;

	// A5: 上次 Search 的整体结果，供上层判断能否进入功能
	bool searchComplete{ false };
	std::int32_t missingRequired{ 0 };
	std::int32_t missingOptional{ 0 };

	// 【2026-12-05 新增】CharacterDataStack 字段偏移的**进程内测量**结论。
	//
	// 为什么必须测量而不是查特征码：
	//   磁盘上 League of Legends.exe 的代码节被 ACE 加密（tools/sigcheck/
	//   compare_disk_vs_runtime.py 实测 15/15 字节全不同），运行时才解密。
	//   所以任何静态推导都无效；SIG_CHARDATASTACK 那条码命中的是
	//   `lea r8,[rbp+0x3648]` —— 一条**栈上局部变量**的 lea，被误当成对象字段偏移，
	//   于是 offsets::AIBaseCommon::CharacterDataStack 变成绝对地址 0x1402D0F1A。
	//
	// 测量方法见 stack_probe.cpp：对候选位移做实证校验（model 名字符集 +
	// AString 长度自洽 + skin 范围 + 名字必须命中编译进来的皮肤表）。
	std::uint64_t stackOffsetProbe{ 0 };      // 选中的候选（0 = 未选出）
	bool stackOffsetProbed{ false };          // 是否已经跑过测量

	// 【2026-12-06 新增】base_skin 相对 CharacterDataStack 块起始的实测偏移。
	//
	// 之前硬编码 0x18（假设 CharacterDataStack = { vector(0x18); base_skin }）。
	// 新版探针在 block 内就地找到 AString 并记录它相对 block 的真实偏移，
	// 存到这里供 base_skin_offset() 使用。0 表示尚未测出（此时退回 0x18）。
	std::uint64_t baseSkinOffsetProbe{ 0 };

	// 【2026-12-06】列表指针测量的状态。与 stackOffsetProbe 同构：
	// listProbed 保证每个进程只扫一次（数据节遍历不便宜），
	// listProbeFound 记录本次装上了几个（0 = 全部失败，保持原样）。
	//
	// 【2026-12-07 卡顿修复】扫描改成**后台线程异步执行**。
	//
	// 事故：真机 pid=3044 日志
	//     21:47:11.188  list probe: BEGIN
	//     21:47:12.072  最后一条 candidate
	//     21:47:15.069  list probe: DONE
	// 整段 3.7 秒，且跑在渲染线程 tid=8280 上 —— 这就是"非常明显的卡顿"。
	// 97823 个槽位 × 37.86us，其中几乎全部耗时是每个候选的 VirtualQuery。
	//
	// 现在：渲染线程只做一次"要不要启动"的判断，真正扫描在独立线程。
	// 渲染线程不再被阻塞，菜单与画面保持流畅。
	//
	// 线程安全：probe_manager_lists() 可能被渲染线程和后台线程同时调用。
	//   · listProbeRunning 由 InterlockedCompareExchange 抢占，只有一个线程真正扫描
	//   · 写入的 offsets::global::* 是 64 位对齐整数，单次写是原子的
	//   · refresh_runtime_pointers() 在扫描线程里调用一次，渲染线程每 3 秒也会调，
	//     两者都只是重读槽位，读到旧值最多晚一帧生效
	//   · listProbed 只在扫描完成时置位，且先写 listProbeFound 再写 listProbed
	//     （释放语义靠 InterlockedExchange 保证）
	bool listProbed{ false };
	std::int32_t listProbeFound{ 0 };
	// 0 = 空闲，1 = 已有线程在扫描。用 InterlockedCompareExchange 抢占。
	volatile long listProbeRunning{ 0 };
	// 已发起的扫描次数（含失败）。失败允许有限次重试，见 finish_list_probe()。
	std::int32_t listProbeAttempts{ 0 };
	static constexpr std::int32_t kMaxProbeAttempts{ 3 };
	// 上一次扫描结束的时刻（GetTickCount64）。用于重试间隔门控。
	std::uint64_t listProbeLastEnd{ 0 };
	static constexpr std::uint64_t kProbeRetryMs{ 5000 };

	// P4: 把每条特征码的扫描结果写入 %TEMP%\r3nz_sig.log
	// 外部无法读取游戏内存（ACE 内核拦截 0xC0000022），
	// 因此命中情况只能从进程内部导出，再离线分析。
	void dumpSignatureReport() const noexcept;

	// 【2026-12-06 新增】从 SIG_PLAYER 的命中指令里解出
	// AIBaseCommon::CharacterDataStack 的字段偏移。
	//
	// 命中的国服码是
	//     48 8B 3D <disp32>   mov  rdi,[rip+disp32]
	//     48 85 FF            test rdi,rdi
	//     74 15               je   +0x15
	//     48 81 C7 <imm32>    add  rdi,imm32        <- rdi = &CharacterDataStack
	// 游戏代码自己就在用 `玩家对象 + imm32`，所以 imm32 就是字段偏移。
	// 这是唯一不需要扫描、不需要猜的来源。
	//
	// 成功时写入 offsets::AIBaseCommon::CharacterDataStack 并返回该值；
	// 返回 0 表示没取到。fp 可为 nullptr（只写心跳，不写报告）。
	std::uint64_t recover_stack_offset_from_player_sig(FILE* fp) const noexcept;

	// 【2026-12-04】轻量刷新 GameClient：只读已解析的槽位，不做任何特征码扫描。
	//
	// 为什么需要它：DllAttach 的等待循环原来靠重复调 Search(true) 来"再试一次"，
	// 但单次 Search 是 8 轮全模块扫描 + 8×2s sleep，实测 17.7 秒。
	// 60 秒等待窗口里有 3/4 的时间都花在扫描上，而不是在等对局加载。
	//
	// 本函数是 O(1)：一次槽位读取 + 一次指针判空。
	// 用于"等 game_state 变 Running"这种高频轮询场景。
	void refresh_client() noexcept;

	// 【2026-12-05】轻量刷新全部运行时指针（Player / heroList / minionList /
	// turretList / championManager）。只读已解析槽位，O(1)，不触发扫描。
	//
	// 为什么必需：SIG_PLAYER 命中的是**全局槽位**，槽位内容要等对局开始才非空。
	// 而 localPlayer 只在 update(false) 里赋值，update(false) 只有 Search(false) 调。
	// 等待循环若不重读该槽位，"对局开始"这个事件永远反映不到 localPlayer 上。
	void refresh_runtime_pointers() noexcept;

	// 【2026-12-05】GameClient 探针：把每个候选槽位的 +0C 值写成
	// "%TEMP%\r3nz_gc_<label>.txt"，每行 "0xRVA <state>"。
	//
	// 用法：在加载界面和进入对局后各调一次，label 不同。
	// 对比两份文件里同一个 RVA 的 state 变化：
	// 只有 GameClient 会从 0 跳成 2。这是动态验证，比静态模式匹配可靠。
	void dumpGameClientProbe(const char* label) noexcept;

	// 【2026-12-06 新增】实证校验某个候选偏移是否真的是 CharacterDataStack。
	//
	// 判据与 stack_probe 完全一致：在当前玩家对象上试读 player+cand，
	// 在块内找长度自洽且命中皮肤表的英雄模型名。任何"看起来像偏移"的
	// 数值（例如 SIG_PLAYER 那条 add 的 imm32=0x1C0）都必须过这一关才能安装。
	//
	// 为什么必须有它：真机上 0x1C0 曾被无条件当作答案安装，把探针实测到的
	// 0x35D8 覆盖掉，换肤因此整局无效。只按"数值范围合理"判定是不够的。
	bool verify_offset_by_model(std::uint64_t cand) const noexcept;
	// 进程内测量 CharacterDataStack 字段偏移（实现见 stack_probe.cpp）。
	// 返回 true 表示已有可用偏移（可能是原本就对，也可能是本次测出来的）。
	bool probe_character_data_stack(AIBaseCommon* player) noexcept;

	// 【2026-12-06】进程内测量 heroList / minionList / turretList 三个全局
	// （实现见 list_probe.cpp）。SIG_HEROLIST / SIG_MINIONLIST / SIG_TURRETLIST
	// 在国服全部 resolved=0，没有这一步小兵、防御塔、野怪换肤永远是死代码。
	//
	// 判据是结构化的：全局槽位 -> ManagerTemplate -> list/length/capacity 自洽，
	// 且首元素的模型名必须是模型形状（英雄还需命中编译进来的皮肤表）。
	// 找不到就保持 0，绝不让换肤循环拿着猜来的指针跑。
	bool probe_manager_lists(AIBaseCommon* player) noexcept;

	// 【2026-12-07】扫描线程完成后的状态落定，由渲染线程调用（O(1)）。
	void finish_list_probe() noexcept;

	// ===================================================================
	// 【2027-01-02 issue #5】SkinId 的进程内测量（实现见 stack_probe.cpp）。
	//
	// 变身英雄掉皮肤、召唤物（夹子/小蜘蛛/影子）特效不换肤，根因相同：
	// 这些路径的皮肤来源是对象上的加密 SkinId 字段（xor_value<int32>），
	// 而国服 SIG_SKINID hits=0，字段从未被写入。
	//
	// 探针只读扫描玩家对象，命中判据见 stack_probe.cpp 的注释；
	// 全部校验通过才写 offsets::AIBaseCommon::SkinId，否则保持 0
	// （change_skin 的 haveSkinId 分支关闭，行为与现在完全一致）。
	// 调用时机由 stack 探针首次成功处驱动，每个进程只跑一次。
	// ===================================================================
	bool probe_skin_id(AIBaseCommon* player) noexcept;
	bool skinIdProbed{ false };
private:
	void update(bool gameClient = true) noexcept;

	// A1: 每条记录可挂多条码：外服码在前、国服码在后，命中即 break。
	// A5: optional=true 表示该条缺失时只降级、不阻塞其它条目。
	//     国服码位置一律写 [SIG_*_CN] 占位，值必须从运行时 dump 提取，禁止臆造。
	//
	// ========================================================================
	// 【2026-12-05】国服码来源：参考工具 LOL动态特效换肤16.23.exe
	//
	// 该工具在同一国服客户端（16.23.843.7614）上能成功换肤，其镜像
	// 0x197F03..0x197FD8 处内嵌了一张**恰好 5 条**的 ASCII 特征码表
	// （NUL 分隔、4 字节对齐、之后紧跟 "League of Legends.exe"/"dxgi.dll"
	// 等模块名与 HidD_* 导出名，可确认是表尾）：
	//
	//   0x197F03  48 8B 3D ? ? ? ? 48 85 FF 74 15 48 81 C7
	//   0x197F33  48 8D 8D ? ? 00 00 44 8B 8C 24 ? ? 00 00
	//   0x197F63  88 54 24 10 55 53 56 57 41 54 41 55 41 56 41
	//   0x197F90  E8 ? ? ? ? 8B ? 34 45 33 C9
	//   0x197FB3  48 8D BB ? ? ? ? C6 83 ? ? ? ? ? 0F 84
	//
	// 逐条对照我们自己的库（tools/sigcheck/verify_ref_sigs.py 输出）：
	//   第 2 条 与 SIG_CHARDATASTACK 逐字节相同       -> 我们 hits=1
	//   第 5 条 与 SIG_SWAPCHAIN    逐字节相同       -> 我们 hits=1
	//   第 3 条 与 SIG_DATASTACK_UPDATE 仅差 push 顺序（55 53 vs 53 55）-> 我们 hits=1
	//   第 1 条 与 SIG_PLAYER 同前导但后段不同       -> 我们 hits=0 ★根因
	//   第 4 条 是全新码，无对应条目
	//
	// 结论：该表与我们的库同源，第 1 条就是 SIG_PLAYER 的国服形态。
	// 我们原来写的后段 `48 3B CF` 在国服不存在，这解释了 hits=0。
	// ========================================================================
	std::vector<offset_signature> gameClientSig
	{
		{
			{
				"48 8B 05 ? ? ? ? 4C 8B FA 83 78 0C 02"
				// [SIG_GAMECLIENT_CN] 待补充：参考工具的 5 条表里没有对应项，
				// 说明它也不依赖 GameClient。保持占位。
			}, true, false, true, 0, &offsets::global::GameClient, false
		}
	};

	std::vector<offset_signature> sigs
	{
		{
			{
				// 【国服优先】参考工具 0x197F03 的同形态码。
				// mov rdi,[rip+disp] ; test rdi,rdi ; je +15h ; add rdi,imm32
				// 语义：读一个全局对象指针，判空后取其内部字段偏移 —— 正是玩家对象。
				"48 8B 3D ? ? ? ? 48 85 FF 74 15 48 81 C7",
				// 外服旧码保留在后：若国服版本回退仍能命中
				"48 8B 3D ? ? ? ? 48 3B CF"
			}, true, false, true, 0, &offsets::global::Player, false
		},
		{
			{
				"48 8B 05 ? ? ? ? 48 8B 78 08 8B 40 10 4C 8D 3C C7 49 3B FF"
				// [SIG_HEROLIST_CN] 待补充（Q1/Q2）
			}, true, false, true, 0, &offsets::global::ManagerTemplate_AIHero_, false
		},
		{
			{
				"48 8B 0D ? ? ? ? 48 69 D0 ? ? 00 00 48 8B 05"
				// [SIG_CHAMPIONMGR_CN] 待补充（Q1/Q2）
			}, true, false, true, 0, &offsets::global::ChampionManager, false
		},
		{
			{
				"48 8B 0D ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? 48 8B C8 48 8B 10"
				// [SIG_MINIONLIST_CN] 待补充（Q1/Q2）
			}, true, false, true, 0, &offsets::global::ManagerTemplate_AIMinionClient_, true
		},
		{
			{
				"48 8B 1D ? ? ? ? 48 8B 5B 28 48 85 DB"
				// [SIG_TURRETLIST_CN] 待补充（Q1/Q2）
			}, true, false, true, 0, &offsets::global::ManagerTemplate_AITurret_, true
		},
		{
			{
				"48 8B 0D ? ? ? ? FF 15 ? ? ? ? 48 8B 05 ? ? ? ?"
				// [SIG_G_WINDOW_CN] 待补充（Q1/Q2）
			}, true, false, true, 0, &offsets::global::Riot__g_window, false
		},
		{
			{
				"48 8D 8D ? ? 00 00 44 8B 8C 24 ? ? 00 00"
				// [SIG_CHARDATASTACK_CN] 待补充（Q1/Q2）
			}, false, true, false, 0, &offsets::AIBaseCommon::CharacterDataStack, false
		},
		{
			{
				"40 38 BB ? ? 00 00 0F 85 ? ? 00 00 66 C7 83 ? ? ? ? ? ? 0F 31 48 C1 E2 20 4C 8D 83 ? ? 00 00 48 0B C2 44 8B CF 48 89 44 24 38 8B D7"
				// [SIG_SKINID_CN] 待补充（Q1/Q2）
			}, false, true, false, 0, &offsets::AIBaseCommon::SkinId, false
		},
		{
			{
				"48 8D BB ? ? ? ? C6 83 ? ? ? ? ? 0F 84"
				// [SIG_SWAPCHAIN_CN] 待补充（Q1/Q2）
			}, false, true, false, 0, &offsets::MaterialRegistry::SwapChain, false
		},
		{
			{
				"E8 ? ? ? ? 48 8D 8D ? ? 00 00 E8 ? ? ? ? 48 85 C0 74 ? 48 85 ED"
				// [SIG_DATASTACK_PUSH_CN] 待补充（Q1/Q2）
			}, true, false, false, 0, &offsets::functions::CharacterDataStack__Push, false
		},
		{
			{
				// 【国服优先】参考工具 0x197F63：多一个 55 (push rbp)，
				// 即 `88 54 24 10 55 53 56 ...`，而我们原来写的是 53 55。
				// 两条都能在国服命中，但按"国服优先"原则把参考版放前面。
				"88 54 24 10 55 53 56 57 41 54 41 55 41 56 41",
				"88 54 24 10 53 55 56 57 41 54 41 55 41 56 41"
				// [SIG_DATASTACK_UPDATE_CN] 已由参考工具确认
			}, true, false, false, 0, &offsets::functions::CharacterDataStack__Update, false
		},
		{
			{
				"E8 ? ? ? ? 8B 57 44"
				// [SIG_MATREGISTRY_CN] 待补充（Q1/Q2）
			}, true, false, false, 0, &offsets::functions::Riot__Renderer__MaterialRegistry__GetSingletonPtr, false
		},
		{
			{
				"E8 ? ? ? ? 0F 57 DB 4C 8B C0 F3 0F 5A DE"
				// [SIG_TRANSLATESTR_CN] 待补充（Q1/Q2）
			}, true, false, false, 0, &offsets::functions::translateString_UNSAFE_DONOTUSE, true
		},
		{
			{
				"E8 ? ? ? ? 4C 3B F8 0F 94 C0"
				// [SIG_GOLDREDIRECT_CN] 待补充（Q1/Q2）
			}, true, false, false, 0, &offsets::functions::GetGoldRedirectTarget, true
		}
	};
};
