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

	const auto stack{ this->get_character_data_stack() };

	// M4: 幂等短路。调用方（Hooks::init）可能因列表长度变化而重复走到这里，
	// 若当前皮肤已是目标值则什么都不做，避免无意义的内存写入。
	if (stack->base_skin.skin == skin && stack->base_skin.model.str && model
		&& std::strcmp(stack->base_skin.model.str, model) == 0) {
		return;
	}

	// 【2026-12-05】SkinId 与 CharacterDataStack 都是必须解析成功的偏移。
	// 国服上若任一条仍是 0，下面的写入会落到**对象自己的头部**
	// （this + 0），把 vtable 指针改掉 —— 下一次虚调用立刻崩游戏。
	// 所以这里必须硬性守卫：拿不到偏移就整段放弃，宁可换肤不生效也不能崩。
	const auto skinIdOff{ offsets::AIBaseCommon::SkinId };
	const auto stackOff{ offsets::AIBaseCommon::CharacterDataStack };
	if (skinIdOff == 0 || skinIdOff >= 0x1000ull || stackOff == 0 || stackOff >= 0x1000ull) {
		static bool once{ false };
		if (!once) {
			once = true;
			r3nz_hb::logv("change_skin SKIPPED: offsets unresolved", "skinId", static_cast<long long>(skinIdOff));
		}
		return;
	}

	reinterpret_cast<xor_value<std::int32_t>*>(std::uintptr_t(this) + skinIdOff)->encrypt(skin);
	stack->base_skin.skin = skin;

	if (!this->checkSpecialSkins(model, skin))
		stack->update(true);
}
