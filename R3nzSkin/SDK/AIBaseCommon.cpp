#include <cstdint>
#include <cstring>
#include <string>

#include "AIBaseCommon.hpp"

#include "../encryption.hpp"
#include "../fnv_hash.hpp"
#include "../offsets.hpp"
#include "../heartbeat.hpp"

#include "../CheatManager.hpp"

// 【2026-12-06 新增】
// 实测的 model.str 在 CharacterDataStack 块内的偏移。
//
// 探针（stack_probe.cpp）在 player 对象里就地找到真实英雄模型名后，会把
// 它相对 block 起始的字节偏移写进 cheatManager.memory->modelStrOffsetProbe。
// 在探针跑之前（或跑失败）这里是 0，调用方回退到结构体默认的 0x18。
std::uint64_t AIBaseCommon::model_str_offset() noexcept
{
	const auto probed{ cheatManager.memory ? cheatManager.memory->modelStrOffsetProbe : 0 };
	if (probed != 0 && probed < 0x1000ull)
		return probed;
	return 0x18;   // SDK/CharacterDataStack.hpp 的默认布局
}

// 按实测偏移读模型名。独立成函数是因为 __try 不能与需要栈展开的 C++ 对象
// 共存于同一函数（C2712），而这里的调用方大多有 std::vector / std::string。
const char* AIBaseCommon::get_model_str() const noexcept
{
	const auto off{ offsets::AIBaseCommon::CharacterDataStack };
	if (off == 0 || off >= kMaxFieldOffset)
		return nullptr;

	const auto block{ reinterpret_cast<std::uintptr_t>(this) + off };
	const auto strOff{ model_str_offset() };

	__try {
		const auto str{ *reinterpret_cast<const char* const*>(block + strOff) };
		if (!str)
			return nullptr;
		// Cheap validity gate: a model name starts with an upper-case letter.
		const char c{ str[0] };
		if (c < 'A' || c > 'Z')
			return nullptr;
		return str;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return nullptr;
	}
}

bool AIBaseCommon::checkSpecialSkins(const char* model, const std::int32_t skin) noexcept
{
	const auto stack{ this->get_character_data_stack() };
	if (!stack)
		return false;

	const auto modelStr{ this->get_model_str() };
	if (!modelStr)
		return false;

	const auto champ_name{ fnv::hash_runtime(modelStr) };

	if (champ_name == FNV("Katarina") && (skin >= 29 && skin <= 36)) {
		stack->base_skin.gear = static_cast<std::int8_t>(0);
	} else if (champ_name == FNV("Renekton") && (skin >= 26 && skin <= 32)) {
		stack->base_skin.gear = static_cast<std::int8_t>(0);
	} else if (champ_name == FNV("MissFortune") && skin == 16) {
		stack->base_skin.gear = static_cast<std::int8_t>(0);
	} else if (champ_name == FNV("Lux") || champ_name == FNV("Sona")) {
		if ((skin == 7 && champ_name == FNV("Lux")) || (skin == 6 && champ_name == FNV("Sona"))) {
			stack->stack.clear();
			stack->push(model, skin);
			return true;
		} else stack->stack.clear();
	} else if (stack->base_skin.gear != static_cast<std::int8_t>(-1) && champ_name != FNV("Kayn")) {
		stack->base_skin.gear = static_cast<std::int8_t>(-1);
	}
	
	return false;
}

void AIBaseCommon::change_skin(const char* model, const std::int32_t skin) noexcept
{
	if (skin == -1)
		return;

	// 【2026-12-05 崩溃修复】两个偏移都必须在合理字段范围内，否则整段放弃。
	//
	// 事故：SkinId 在国服 hits=0（offset 0），CharacterDataStack 解析成了绝对地址
	// (0x1402D0F1A)。旧实现先解引用 stack 再检查偏移，于是 player+5.4GB 被当成
	// CharacterDataStack 读，Present 每帧一次访问冲突。
	// 现在把检查提到**任何解引用之前**。
	const auto skinIdOff{ offsets::AIBaseCommon::SkinId };
	const auto stackOff{ offsets::AIBaseCommon::CharacterDataStack };
	if (stackOff == 0 || stackOff >= kMaxFieldOffset) {
		static bool once{ false };
		if (!once) {
			once = true;
			r3nz_hb::logv("change_skin SKIPPED: stack offset unusable", "stackOff",
				static_cast<long long>(stackOff));
		}
		return;
	}

	const auto stack{ this->get_character_data_stack() };
	if (!stack)
		return;

	// M4: 幂等短路。调用方（Hooks::init）可能因列表长度变化而重复走到这里，
	// 若当前皮肤已是目标值则什么都不做，避免无意义的内存写入。
	{
		const auto curModel{ this->get_model_str() };
		if (stack->base_skin.skin == skin && curModel && model
			&& std::strcmp(curModel, model) == 0) {
			return;
		}
	}

	// 【2026-12-06 关键修复】SkinId 在国服从未命中（hits=0，offset 恒为 0）。
	// 旧代码把 `skinIdOff == 0` 当致命条件直接 return —— 这等于**所有换肤
	// 请求都被静默丢弃**，是"完全换不了皮肤"的最直接原因之一。
	//
	// 正确的判断是：
	//   · CharacterDataStack 偏移必须可用（它是写入的唯一入口）
	//   · SkinId 可用则一并写（加密字段，游戏用它做校验）
	//   · SkinId 不可用就只写 CharacterDataStack，换肤仍能生效
	//
	// 真机上 SkinId 一直是 0，所以下面这条日志会说明"仅走 stack 路径"。
	if (stackOff == 0 || stackOff >= kMaxFieldOffset)
		return;

	const bool haveSkinId{ skinIdOff != 0 && skinIdOff < kMaxFieldOffset };
	{
		static bool once{ false };
		if (!once) {
			once = true;
			r3nz_hb::logv("change_skin skinId path", "haveSkinId", haveSkinId ? 1 : 0);
		}
	}

	if (haveSkinId)
		reinterpret_cast<xor_value<std::int32_t>*>(std::uintptr_t(this) + skinIdOff)->encrypt(skin);

	stack->base_skin.skin = skin;

	if (!this->checkSpecialSkins(model, skin))
		stack->update(true);
}
