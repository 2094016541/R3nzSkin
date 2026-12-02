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

	// P4: 把每条特征码的扫描结果写入 %TEMP%\r3nz_sig.log
	// 外部无法读取游戏内存（ACE 内核拦截 0xC0000022），
	// 因此命中情况只能从进程内部导出，再离线分析。
	void dumpSignatureReport() const noexcept;
private:
	void update(bool gameClient = true) noexcept;

	// A1: 每条记录可挂多条码：外服码在前、国服码在后，命中即 break。
	// A5: optional=true 表示该条缺失时只降级、不阻塞其它条目。
	//     国服码位置一律写 [SIG_*_CN] 占位，值必须从运行时 dump 提取，禁止臆造。
	std::vector<offset_signature> gameClientSig
	{
		{
			{
				"48 8B 05 ? ? ? ? 4C 8B FA 83 78 0C 02"
				// [SIG_GAMECLIENT_CN] 待补充（Q1/Q2）
			}, true, false, true, 0, &offsets::global::GameClient, false
		}
	};

	std::vector<offset_signature> sigs
	{
		{
			{
				"48 8B 3D ? ? ? ? 48 3B CF"
				// [SIG_PLAYER_CN] 待补充（Q1/Q2）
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
				"88 54 24 10 53 55 56 57 41 54 41 55 41 56 41"
				// [SIG_DATASTACK_UPDATE_CN] 待补充（Q1/Q2）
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
