#include <cstdint>
#include <cstring>
#include <string>

#include "AIBaseCommon.hpp"

#include "../encryption.hpp"
#include "../fnv_hash.hpp"
#include "../offsets.hpp"
#include "../heartbeat.hpp"

#include "../CheatManager.hpp"

// ===========================================================================
// 【2026-12-06 关键修正】为什么这里全部改成"从实测偏移推导"
// ===========================================================================
//
// 四轮真机探测（125 候选 / 2081 全扫 / 从 SIG_PLAYER 解 imm）之所以全部零命中，
// 根因不是偏移找得不够远，而是**间接层级错了**：
//
//   CharacterDataStack 是 player 对象的**内联字段**，
//   块地址 = player + 0x1C0（游戏自己用 `add rdi,imm32` 算出来的）。
//
// 旧探针在 player+off 处取内容再当指针解引用，多跳了一层，读到的自然全是
// 浮点矩阵 / 虚表 / 小整数，96 字节里当然没有英雄名。
//
// 修好这一层之后，第二个问题是块内的字段位置。SDK 原本假设
//     CharacterDataStack { std::vector<...> stack; CharacterStackData base_skin; }
//     => base_skin 在 +0x18
// 探针现在不假设这一点，而是在 block 内就地找到 AString 并记录真实位置。
// 下面的 base_skin_offset() 就是那个结论的唯一出口，所有字段访问都由它推导。
// ===========================================================================

// model 的 AString 在块内的实测偏移；未测出时用 SDK 的默认布局 0x18。
//
// 【2026-12-06 命名修正】这个函数原名 base_skin_offset()，是**有歧义且危险**的：
// 它返回的其实是 `base_skin.model` 这个 AString 的偏移，不是 base_skin 的起始。
// 两者在 SDK 布局里恰好相同（model 是 base_skin 的第一个成员，偏移 0），
// 所以 0x18 时混用没问题；但真机实测 0x88 时，"把 0x88 当 base_skin 起点、
// 再 +0x20 去写 skin"就会写到 model 的 len/cap 字段上，属于静默破坏。
//
// 现在改名为 model_a_string_offset()，语义单一：只表示 model.str 在哪。
// 任何需要 base_skin 起始或 skin 字段的地方，都不能由它推导。
std::uint64_t AIBaseCommon::model_a_string_offset() noexcept
{
	const auto off{ offsets::AIBaseCommon::CharacterDataStack_BaseSkin };
	if (off != 0 && off < 0x1000ull)
		return off;
	return 0x18;   // SDK/CharacterStackData.hpp 的默认布局
}

// 兼容旧调用点：语义等同于 model_a_string_offset()。
std::uint64_t AIBaseCommon::base_skin_offset() noexcept
{
	return model_a_string_offset();
}

// 按实测偏移读模型名。独立成函数是因为 __try 不能与需要栈展开的 C++ 对象
// 共存于同一函数（C2712），而这里的调用方大多有 std::vector / std::string。
const char* AIBaseCommon::get_model_str() const noexcept
{
	const auto off{ offsets::AIBaseCommon::CharacterDataStack };
	if (off == 0 || off >= kMaxFieldOffset)
		return nullptr;

	const auto block{ reinterpret_cast<std::uintptr_t>(this) + off };
	const auto strField{ block + model_a_string_offset() };

	__try {
		// AString = { const char* str; int32 length; int32 capacity; }
		const auto str{ *reinterpret_cast<const char* const*>(strField) };
		if (!str)
			return nullptr;
		const auto len{ *reinterpret_cast<const std::int32_t*>(strField + 8) };
		// 长度自洽性是第二重闸门：模型名 3..39 字符，且必须真的可读。
		// 只有指针非空就返回，会把"指针指向随机数据"当成有效模型名。
		if (len < 3 || len > 39)
			return nullptr;
		// 首字节必须是大写字母：英雄模型名都以大写字母开头
		// （Ahri / LeeSin / MonkeyKing / SRU_Baron ...）。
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
		stack->set_gear(static_cast<std::int8_t>(0));
	} else if (champ_name == FNV("Renekton") && (skin >= 26 && skin <= 32)) {
		stack->set_gear(static_cast<std::int8_t>(0));
	} else if (champ_name == FNV("MissFortune") && skin == 16) {
		stack->set_gear(static_cast<std::int8_t>(0));
	} else if (champ_name == FNV("Lux") || champ_name == FNV("Sona")) {
		// 【2026-12-06】vector 操作只在布局已验证时执行。
		// 布局与 SDK 声明不符时，`stack->stack` 这个 std::vector 的位置也不可信，
		// clear()/push() 会操作错位内存 —— 写错内存比不写危险得多。
		const bool verified{ CharacterDataStack::layout_verified() };
		if ((skin == 7 && champ_name == FNV("Lux")) || (skin == 6 && champ_name == FNV("Sona"))) {
			if (verified) {
				stack->stack.clear();
				stack->push(model, skin);
				return true;
			}
			return false;   // 布局未验证：不做 vector 操作，交给 update(true)
		}
		if (verified)
			stack->stack.clear();
	} else if (stack->get_gear() != static_cast<std::int8_t>(-1) && champ_name != FNV("Kayn")) {
		stack->set_gear(static_cast<std::int8_t>(-1));
	}
	
	return false;
}

void AIBaseCommon::change_skin(const char* model, const std::int32_t skin,
	bool force_rebuild) noexcept
{
	if (skin == -1)
		return;

	// 【2026-12-05 崩溃修复】偏移必须在合理字段范围内，否则整段放弃。
	//
	// 事故：SkinId 在国服 hits=0（offset 0），CharacterDataStack 解析成了绝对地址
	// (0x1402D0F1A)。旧实现先解引用 stack 再检查偏移，于是 player+5.4GB 被当成
	// CharacterDataStack 读，Present 每帧一次访问冲突。
	// 现在把检查提到**任何解引用之前**。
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
	//
	// 【2026-12-06】这里原来直接读 stack->base_skin.skin —— 那是按 SDK 的
	// 「base_skin 在 0x18」算的地址，真机 strOff=0x88 时读的是块内无关位置。
	// 改走 get_skin()：它按实测偏移取址，且未测出时返回 -1（此时短路不成立，
	// 继续往下走，由 set_skin() 自己决定能否写）。
	//
	// 【2027-01-02 issue #6】force_rebuild 时跳过本短路：看护的确认步要在
	// "字段值已正确、但外观重建撞车停在半成品"的场景下无条件重建一次。
	{
		if (!force_rebuild) {
			const auto curModel{ this->get_model_str() };
			const auto curSkin{ stack->get_skin() };
			if (curSkin >= 0 && curSkin == skin && curModel && model
				&& std::strcmp(curModel, model) == 0
				&& stack->front_matches(skin)) {
				return;
			}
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
	const auto skinIdOff{ offsets::AIBaseCommon::SkinId };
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

	// ===================================================================
	// 路径选择：直接写 base_skin.skin 为首选，push 仅作补充
	//
	// 偏移定论（doc 22，真机 BLOCK DUMP 逐字段核对，非推理）：
	//   CharacterDataStack = player + 0x3648
	//   块内 base_skin.model 的 AString = +0x18
	//   skin = +0x20（即 AString 起点之后 0x20）
	//   gear = +0x84
	// 这三个值由 stack_probe.cpp 在真机上验证后填入 offsets::*，不要写死。
	//
	//   首选：直接写 base_skin.skin + update(true)
	//         位置已证实；SIG_DATASTACK_UPDATE 在国服 resolved=1（0x2214D0）。
	//   兜底：push(model, skin)
	//         SIG_DATASTACK_PUSH 在国服 hits=0，实际调不到；保留代码以便
	//         特征码补齐后自动生效。
	//
	// 上一版把 push 当首选，但 push 根本不可用；而直接写又被
	// layout_verified() 拦住（当时误认为 strOff=0x88、布局不符）。两条路都堵死。
	// ===================================================================
	{
		static bool once{ false };
		if (!once) {
			once = true;
			char detail[240]{};
			wsprintfA(detail,
				"stackOff=0x%I64X aStringOff=0x%I64X skinAddr=%d skin=%ld model=%s layoutOk=%d",
				static_cast<unsigned long long>(stackOff),
				static_cast<unsigned long long>(base_skin_offset()),
				stack->skin_addr() != 0 ? 1 : 0,
				static_cast<long>(skin), model ? model : "(null)",
				CharacterDataStack::layout_verified() ? 1 : 0);
			r3nz_hb::log("change_skin: dispatch", detail);
		}
	}

	// 首选：直接写 base_skin.skin。skin_addr() 现在总是返回有效地址
	// （基址已证实，间距由 dump 核对）。
	stack->set_skin(skin);

	// 【2026-12-07 死亡重生后皮肤重置修复】把 stack(vector) 首元素的 skin
	// 一并对齐。只写 base_skin 是不够的：游戏重生时用 stack 里的记录重建
	// 角色外观，那份记录是开局写进去的默认值（SIG_DATASTACK_PUSH 在国服
	// hits=0，push() 从未成功执行过），所以一重生就退回默认皮肤，而
	// base_skin 仍是我们写的值 —— 这正是"菜单认为还是皮肤 13"的原因。
	//
	// 位置安全性：这里只在 layout_verified() 为真（真机实测 +0x18）时读写，
	// 元素间距 0x20 由 CharacterStackData 声明与 dump 一致；不可用时
	// set_front_skin() 静默返回 false（并留一条日志），不影响换肤本身。
	if (stack->set_front_skin(skin)) {
		static bool once{ false };
		if (!once) {
			once = true;
			r3nz_hb::logv("change_skin: stack front synced", "skin", skin);
		}
	}

	// 同时写 stack(vector) 里的记录：把模型名一起更新，
	// 这样游戏重建材质时能拿到正确的 model + skin 组合。
	// push 在国服不可用（SIG hits=0），所以它只是"如果可用就更完整"的补充。
	if (model && model[0])
		stack->push(model, skin);

	if (!this->checkSpecialSkins(model, skin))
		stack->update(true);
}
