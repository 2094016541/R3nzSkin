#include <cstdint>
#include <cstring>
#include <string>

#include "AIBaseCommon.hpp"

#include "../encryption.hpp"
#include "../fnv_hash.hpp"
#include "../offsets.hpp"
#include "../heartbeat.hpp"

#include "../CheatManager.hpp"

bool AIBaseCommon::checkSpecialSkins(const char* model, const std::int32_t skin) noexcept
{
	const auto stack{ this->get_character_data_stack() };
	const auto champ_name{ fnv::hash_runtime(stack->base_skin.model.str) };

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
	if (skinIdOff == 0 || skinIdOff >= kMaxFieldOffset
		|| stackOff == 0 || stackOff >= kMaxFieldOffset) {
		static bool once{ false };
		if (!once) {
			once = true;
			r3nz_hb::logv("change_skin SKIPPED: offsets unresolved", "skinId",
				static_cast<long long>(skinIdOff));
			r3nz_hb::logv("change_skin SKIPPED: stack offset", "stackOff",
				static_cast<long long>(stackOff));
		}
		return;
	}

	const auto stack{ this->get_character_data_stack() };
	if (!stack)
		return;

	// M4: 幂等短路。调用方（Hooks::init）可能因列表长度变化而重复走到这里，
	// 若当前皮肤已是目标值则什么都不做，避免无意义的内存写入。
	if (stack->base_skin.skin == skin && stack->base_skin.model.str && model
		&& std::strcmp(stack->base_skin.model.str, model) == 0) {
		return;
	}

	reinterpret_cast<xor_value<std::int32_t>*>(std::uintptr_t(this) + skinIdOff)->encrypt(skin);
	stack->base_skin.skin = skin;

	if (!this->checkSpecialSkins(model, skin))
		stack->update(true);
}
