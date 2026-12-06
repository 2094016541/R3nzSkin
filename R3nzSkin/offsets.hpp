#pragma once

#include <cstdint>

namespace offsets {
	namespace GameObject {
		namespace VTable {
			enum {
				IsLaneMinion = 0xEB, // E8 ? ? ? ? 84 C0 0F 84 ? ? ? ? 39 1F
				IsEliteMinion = IsLaneMinion + 0x1,
				IsEpicMinion = IsEliteMinion + 0x1,
				IsMinion = IsEpicMinion + 0x4,
				IsJungle = IsMinion + 0x1
			};
		};
		enum {
			Team = 0x3C,
			Name = 0x60
		};
	};

	namespace global {
		inline std::uint64_t Player{ 0 };
		inline std::uint64_t ChampionManager{ 0 };
		inline std::uint64_t Riot__g_window{ 0 };
		inline std::uint64_t ManagerTemplate_AIMinionClient_{ 0 };
		inline std::uint64_t ManagerTemplate_AIHero_{ 0 };
		inline std::uint64_t ManagerTemplate_AITurret_{ 0 };
		inline std::uint64_t GameClient{ 0 };
	};

	namespace AIBaseCommon {
		// 【2026-12-06 关键修正】CharacterDataStack 是**内联字段**，不是指针。
		//
		// 依据：SIG_PLAYER 命中的国服指令是
		//     48 8B 3D <disp32>   mov  rdi,[rip+disp32]   ; rdi = 全局玩家对象
		//     48 85 FF            test rdi,rdi
		//     74 15               je   +0x15
		//     48 81 C7 <imm32>    add  rdi,imm32          ; rdi = &CharacterDataStack
		// 游戏自己就在用 `玩家对象 + imm32` 当 CharacterDataStack 用，所以
		// imm32（真机实测 0x1C0）就是字段偏移，block = player + imm。
		//
		// 之前四轮探针把 player+off 处的**内容**当指针再解引用一层，等于多跳
		// 一次，因此 2081 个候选全部 shaped=0。这是换肤彻底不生效的根因。
		inline std::uint64_t CharacterDataStack{ 0 };

		// 【2026-12-06 新增】base_skin 相对 block 起始的实测偏移。
		//
		// offsetof(CharacterDataStack, base_skin) 在 SDK 的假设里是 0x18
		// （std::vector = 24 字节）。探针不假设这一点，而是在 block 内就地
		// 找到真实 AString 并记下位置。若实测 != 0x18，说明结构体布局与本
		// 客户端不一致，后续所有字段都必须按这个偏移重新推导
		// （见 AIBaseCommon::base_skin_offset()）。
		inline std::uint64_t CharacterDataStack_BaseSkin{ 0 };

		inline std::uint64_t SkinId{ 0 };
	};

	namespace MaterialRegistry {
		inline std::uint64_t SwapChain{ 0 };
	};

	namespace functions {
		inline std::uint64_t Riot__Renderer__MaterialRegistry__GetSingletonPtr{ 0 };
		inline std::uint64_t translateString_UNSAFE_DONOTUSE{ 0 };
		inline std::uint64_t CharacterDataStack__Push{ 0 };
		inline std::uint64_t CharacterDataStack__Update{ 0 };
		inline std::uint64_t GetGoldRedirectTarget{ 0 };
	};
};
