#pragma warning(disable: 28182 6011)

#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "CheatManager.hpp"
#include "Memory.hpp"
#include "Offsets.hpp"
#include "heartbeat.hpp"

// A4: 重试上限。旧实现是 while(true) + sleep 2s + MessageBoxA，
// 全屏时弹框不可见，表现为"游戏卡死"。这里改为有上限，超限即降级退出。
static constexpr std::int32_t RETRY_MAX{ 8 };

// 前置声明：dumpSignatureReport() 的诊断段要用，定义在下方 Search 之前。
static bool readable(const void* addr, size_t n) noexcept;

// A3: 把 pattern 转成字节表（-1 表示通配）。与旧实现等价，但显式声明可用性。
static std::vector<std::int32_t> pattern_to_byte(const char* pattern) noexcept
{
	std::vector<std::int32_t> bytes{};
	const auto start{ const_cast<char*>(pattern) };
	const auto end{ const_cast<char*>(pattern) + strlen(pattern) };

	for (auto current{ start }; current < end; ++current) {
		if (*current == '?') {
			++current;
			if (*current == '?')
				++current;
			bytes.push_back(-1);
		} else {
			bytes.push_back(strtoul(current, &current, 16));
		}
	}
	return bytes;
}

// A3: 逐节扫描。旧实现只用 IMAGE_FIRST_SECTION 的 SizeOfRawData，
// 镜像内存里 raw 与 virtual 不一致时会漏扫/越界。
// 这里遍历全部节区，长度取 max(SizeOfRawData, VirtualSize)。
static std::vector<std::uint8_t*> find_signature_all(const wchar_t* szModule, const char* szSignature) noexcept
{
	std::vector<std::uint8_t*> results{};

	const auto module{ ::GetModuleHandleW(szModule) };
	if (!module)
		return results;

	const auto dosHeader{ reinterpret_cast<PIMAGE_DOS_HEADER>(module) };
	if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE)
		return results;

	const auto ntHeaders{ reinterpret_cast<PIMAGE_NT_HEADERS>(reinterpret_cast<std::uint8_t*>(module) + dosHeader->e_lfanew) };
	if (ntHeaders->Signature != IMAGE_NT_SIGNATURE)
		return results;

	const auto patternBytes{ pattern_to_byte(szSignature) };
	const auto s{ patternBytes.size() };
	if (s == 0)
		return results;
	const auto d{ patternBytes.data() };

	const auto sectionCount{ ntHeaders->FileHeader.NumberOfSections };
	const auto section{ IMAGE_FIRST_SECTION(ntHeaders) };

	MEMORY_BASIC_INFORMATION mbi{};
	const std::uint8_t* next_check_address{ nullptr };

	for (auto k{ 0u }; k < sectionCount; ++k) {
		const auto& sec{ section[k] };

		// 只扫有执行权限或含代码的节；跳过重定位/调试节以省时间
		const bool codeLike{ (sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0
			|| (sec.Characteristics & IMAGE_SCN_CNT_CODE) != 0 };
		if (!codeLike)
			continue;

		const auto scanBytes{ reinterpret_cast<std::uint8_t*>(module) + sec.VirtualAddress };
		std::uint32_t size{ sec.Misc.VirtualSize };
		if (sec.SizeOfRawData > size)
			size = sec.SizeOfRawData;

		if (size < s)
			continue;

		for (std::uint32_t i{ 0 }; i < size - s; ++i) {
			bool found{ true };
			for (std::uint32_t j{ 0 }; j < s; ++j) {
				const auto current_address{ scanBytes + i + j };

				if (current_address >= next_check_address) {
					if (!::VirtualQuery(current_address, &mbi, sizeof(mbi)))
						break;

					if (mbi.Protect == PAGE_NOACCESS) {
						const auto skip{ reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize
							- (reinterpret_cast<std::uintptr_t>(scanBytes) + i) };
						i += static_cast<std::uint32_t>(skip);
						found = false;
						break;
					}
					next_check_address = static_cast<std::uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
				}

				if (scanBytes[i + j] != d[j] && d[j] != -1) {
					found = false;
					break;
				}
			}

			if (found)
				results.push_back(&scanBytes[i]);

			// 单条码命中过多时截断，避免病态输入拖垮搜索
			if (results.size() >= 64)
				return results;

			// i 可能被上面的 skip 推越过 size，下一轮循环条件会兜住
			if (i >= size - s)
				break;
		}
	}

	return results;
}

// 兼容旧接口：只取第一处命中（运行期仍取首个，但 P4 阶段的离线校验用 all 版本）
[[nodiscard]] static std::uint8_t* find_signature(const wchar_t* szModule, const char* szSignature) noexcept
{
	const auto all{ find_signature_all(szModule, szSignature) };
	return all.empty() ? nullptr : all.front();
}

void Memory::update(bool gameClient) noexcept
{
	// 【2026-12-03】修复野指针崩溃（0xc0000005）。
	//
	// 原写法：
	//     const auto slot{ reinterpret_cast<GameClient**>(base + offsets::global::GameClient) };
	//     this->client = slot ? *slot : nullptr;
	// 问题：特征码未解析时 offsets::global::GameClient == 0，于是 slot == base（永远非空），
	// `slot ?` 判空完全无效，会去解引用模块映像头（MZ/PE）并把结果当成 GameClient*。
	// 随后 DllAttach 里 client 非空 -> 读 client->game_state -> 访问冲突。
	//
	// 正确做法：偏移为 0 就说明这条没解析成功，直接置空，绝不读 base。
	const auto valid_slot = [this](std::uint64_t off) -> void** {
		if (off == 0 || off >= 0x10000000ull)   // 0=未解析；过大视为非法
			return nullptr;
		return reinterpret_cast<void**>(this->base + off);
	};

	if (gameClient) {
		const auto slot{ valid_slot(offsets::global::GameClient) };
		this->client = slot ? static_cast<GameClient*>(*slot) : nullptr;
	} else {
		const auto rd = [&](std::uint64_t off) -> void* {
			const auto p{ valid_slot(off) };
			return p ? *p : nullptr;
		};

		this->localPlayer     = static_cast<AIBaseCommon*>(rd(offsets::global::Player));
		this->heroList        = static_cast<ManagerTemplate<AIHero>*>(rd(offsets::global::ManagerTemplate_AIHero_));
		this->minionList      = static_cast<ManagerTemplate<AIMinionClient>*>(rd(offsets::global::ManagerTemplate_AIMinionClient_));
		this->turretList      = static_cast<ManagerTemplate<AITurret>*>(rd(offsets::global::ManagerTemplate_AITurret_));
		this->championManager = static_cast<ChampionManager*>(rd(offsets::global::ChampionManager));

		// 【2026-12-06】列表探针（list_probe.cpp）会在运行期把
		// ManagerTemplate_* 三个偏移改写成实测值。上面的 rd() 已经用的是
		// 改写后的偏移，所以这里不需要额外处理 —— 但必须保证 update()
		// 不会在探针之前把它们清成 0 之后又不再重读。
		// 实际上 update() 每次都会重读，所以只要 offsets 已被探针写入，
		// 下一次 update()/refresh_runtime_pointers() 就会取到正确指针。
		// 这里仅记录一次状态，便于日志核对时序。
		{
			static bool logged{ false };
			if (!logged && this->listProbeFound > 0) {
				logged = true;
				char detail[160]{};
				wsprintfA(detail, "installed=%ld heroList=0x%I64X minionList=0x%I64X turretList=0x%I64X",
					static_cast<long>(this->listProbeFound),
					static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(this->heroList)),
					static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(this->minionList)),
					static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(this->turretList)));
				r3nz_hb::log("memory::update picked up probed lists", detail);
			}
		}

		// 函数指针同理：未解析时不能拿 base + 0 去调用
		this->materialRegistry = 0;
		if (const auto fnOff{ offsets::functions::Riot__Renderer__MaterialRegistry__GetSingletonPtr };
			fnOff != 0 && fnOff < 0x10000000ull) {
			const auto fn{ reinterpret_cast<std::uintptr_t(__fastcall*)()>(this->base + fnOff) };
			if (fn)
				this->materialRegistry = fn();
		}

		this->swapChain = nullptr;
		if (this->materialRegistry != 0) {
			const auto swOff{ offsets::MaterialRegistry::SwapChain };
			if (swOff != 0 && swOff < 0x10000000ull)
				this->swapChain = *reinterpret_cast<IDXGISwapChain**>(this->materialRegistry + swOff);
		}

		this->window = nullptr;
		if (const auto wOff{ offsets::global::Riot__g_window }; wOff != 0 && wOff < 0x10000000ull)
			this->window = *reinterpret_cast<HWND*>(this->base + wOff);

		this->translateString = nullptr;
		if (const auto tOff{ offsets::functions::translateString_UNSAFE_DONOTUSE };
			tOff != 0 && tOff < 0x10000000ull)
			this->translateString = reinterpret_cast<translateString_t>(this->base + tOff);
	}
}

// ===================================================================
// 【2026-12-06 新增】从 SIG_PLAYER 的命中指令里直接读出
// AIBaseCommon::CharacterDataStack 的字段偏移。
//
// 这是**唯一权威来源**，不需要扫描、不需要猜：
//
//   命中的国服码（SIG_PLAYER 第一条）：
//       48 8B 3D <disp32>   mov  rdi, [rip+disp32]   ; rdi = 全局玩家对象
//       48 85 FF            test rdi, rdi
//       74 15               je   +0x15
//       48 81 C7 <imm32>    add  rdi, imm32           ; rdi = &CharacterDataStack
//
//   游戏自己的代码在用 `玩家对象 + imm32` 当 CharacterDataStack 用，
//   所以 imm32 就是那个字段偏移。
//
// 为什么之前的扫描全部失败（真机 14:32 那局）：
//   · SIG_CHARDATASTACK 命中的是 `lea r8,[rbp+0x3648]` —— 栈上局部变量，
//     算出来是绝对地址 0x1402D0F1A，不是字段偏移；
//   · 探针在 [0, 0x2000) 漫扫 2081 个候选，结果 shaped=0、r2_nullstr=1843，
//     说明真实的 CharacterDataStack 根本不在这个窗口内；
//   · 而 SIG_PLAYER 的 imm32 就在指令里明写着。
//
// 返回值：取到的偏移（已写入 offsets 并返回），0 表示没取到。
// 参数 fp 可以为 nullptr（此时不写详细报告，只写心跳）。
std::uint64_t Memory::recover_stack_offset_from_player_sig(FILE* fp) const noexcept
{
	// ===================================================================
	// 【2026-12-06 真机日志揭示的第二处致命缺陷】
	//
	// 这个函数曾无条件把 SIG_PLAYER 的 imm32（= 0x1C0）写进
	// offsets::AIBaseCommon::CharacterDataStack。而真机日志证明 0x1C0 不是
	// CharacterDataStack 的偏移：
	//
	//   19:29:11.063  stack probe: FOUND  fieldOff=0x35D8 ... model=Jinx
	//   19:29:14.106  stack offset recovered from SIG_PLAYER imm  off=448
	//   19:29:21.888  stack offset recovered from SIG_PLAYER imm  off=448
	//
	// 探针在 19:29:11 用实证找到了 0x35D8（并在块内 0x88 处读出了真实模型名
	// Jinx），随后 Search 尾声和 wait loop 各调用一次本函数，把它覆盖回 0x1C0。
	// 于是堆栈探针"测对了但保存不下来"，换肤必然不生效。
	//
	// 0x35D8 的可信度还有独立佐证：list_probe 用 stackOff=0x35D8 +
	// baseSkinOff=0x88 成功读取了 46 个英雄、13 个小兵、24 个防御塔对象
	// （INSTALLED 三份 list）。若 0x35D8 是误报，46 个不同对象在同一偏移上
	// 不可能同时读出合法模型名。
	//
	// 为什么 SIG_PLAYER 的 imm 不是 CharacterDataStack：
	//   那条指令是 `add rdi,imm32`，游戏用它算某个内联字段的地址，但**不是**
	//   CharacterDataStack。它是同一个函数里另一处字段访问。第 3 轮把这个值
	//   当作答案，是因为当时只有它看起来"像"偏移 —— 属于缺乏实证的误判。
	//
	// 现在的规则（三条，缺一不可）：
	//   1. 探针已经测出实证偏移 → 本函数直接让位，绝不覆盖
	//   2. 否则先做实证校验（verify_offset_by_model），通过才采用
	//   3. 校验不通过就把值记进报告但**不安装**，让探针继续找
	// ===================================================================

	// ---- 规则 1：实证偏移优先，imm 不得覆盖 ----
	if (offsets::AIBaseCommon::CharacterDataStack_BaseSkin != 0
		&& AIBaseCommon::stack_offset_usable()) {
		if (fp) {
			std::fprintf(fp,
				"  (probe already measured fieldOff=0x%llX baseSkinOff=0x%llX; SIG_PLAYER imm ignored)\n",
				static_cast<unsigned long long>(offsets::AIBaseCommon::CharacterDataStack),
				static_cast<unsigned long long>(offsets::AIBaseCommon::CharacterDataStack_BaseSkin));
		}
		return offsets::AIBaseCommon::CharacterDataStack;
	}

	// 找到 Player 那一条特征码
	const offset_signature* playerSig{ nullptr };
	for (const auto& s : this->sigs) {
		if (s.offset == &offsets::global::Player) {
			playerSig = &s;
			break;
		}
	}
	if (!playerSig)
		return 0;

	for (const auto& pattern : playerSig->pattern) {
		const auto hits{ find_signature_all(nullptr, pattern.c_str()) };
		for (size_t k = 0; k < hits.size(); ++k) {
			const auto hit{ reinterpret_cast<const std::uint8_t*>(hits[k]) };

			// 命中点 = 48 8B 3D <disp32>（7 字节）
			// 之后 = 48 85 FF (3) + 74 xx (2) = 12 字节，然后才是 add
			const auto add{ hit + 12 };

			const auto rva{ static_cast<unsigned long long>(
				reinterpret_cast<std::uintptr_t>(hit)
				- static_cast<std::uintptr_t>(this->base)) };

			if (add[0] != 0x48 || add[1] != 0x81 || add[2] != 0xC7) {
				if (fp) {
					std::fprintf(fp,
						"  hit[%zu] rva=0x%llX  add-pattern mismatch at +12: %02X %02X %02X\n",
						k, rva, add[0], add[1], add[2]);
				}
				continue;
			}

			std::int32_t imm{ 0 };
			std::memcpy(&imm, add + 3, sizeof(imm));

			if (fp) {
				std::fprintf(fp,
					"  hit[%zu] rva=0x%llX  add-bytes: %02X %02X %02X %02X %02X %02X %02X\n",
					k, rva, add[0], add[1], add[2], add[3], add[4], add[5], add[6]);
				std::fprintf(fp, "  >>> immediate = 0x%X (%d)\n", imm, imm);
			}

			// 只接受正的、落在合理字段范围内的偏移。
			if (imm <= 0 || static_cast<std::uint64_t>(imm) >= AIBaseCommon::max_field_offset()) {
				if (fp)
					std::fprintf(fp, "  >>> REJECTED (out of plausible field range)\n");
				continue;
			}

			// ---- 规则 2/3：必须通过实证校验才安装 ----
			//
			// 校验方式与探针一致：拿当前玩家对象试一下，看 player+imm 处能否
			// 读出一个长度自洽、且命中皮肤表的英雄模型名。不能只看"偏移像不像"。
			if (this->verify_offset_by_model(static_cast<std::uint64_t>(imm))) {
				offsets::AIBaseCommon::CharacterDataStack =
					static_cast<std::uint64_t>(imm);
				r3nz_hb::logv("stack offset accepted from SIG_PLAYER imm (model verified)", "off",
					static_cast<long long>(imm));
				if (fp) {
					std::fprintf(fp,
						"  >>> ACCEPTED: imm 0x%X verified against a real champion model\n", imm);
				}
				return static_cast<std::uint64_t>(imm);
			}

			r3nz_hb::logv("stack offset: SIG_PLAYER imm NOT installed (model check failed)", "off",
				static_cast<long long>(imm));
			if (fp) {
				std::fprintf(fp,
					"  >>> NOT INSTALLED: no champion model at player+0x%X -- imm is a different field\n", imm);
			}
		}
	}

	r3nz_hb::log("stack offset: SIG_PLAYER imm not usable");
	return 0;
}

void Memory::dumpSignatureReport() const noexcept
{
	// P4: 进程内扫描结果的唯一出口。
	// 【2026-12-05】原来只写 %TEMP%\r3nz_sig.log。真机上这个路径并不可靠：
	// 宿主若从被改过 TEMP 的终端拉起，文件会落到那个子目录；
	// 而受控宿主里 %TEMP% 干脆写不进去。结果就是"扫描跑完了但没证据"。
	// 现在与心跳一致，写三处，任一处可用即可取到。
	wchar_t tmp[MAX_PATH]{};
	const auto haveTmp{ ::GetTempPathW(MAX_PATH, tmp) > 0 };

	std::wstring pTmp;
	if (haveTmp) { pTmp = tmp; pTmp += L"r3nz_sig.log"; }

	wchar_t local[MAX_PATH]{};
	std::wstring pLocal;
	if (::GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) > 0 && local[0]) {
		pLocal = local; pLocal += L"\\Temp\\r3nz_sig.log";
	}

	std::wstring pBeside;
	{
		wchar_t self[MAX_PATH]{};
		HMODULE hSelf{ nullptr };
		// 取本模块路径。这里必须传一个**本模块内的数据地址**：
		// &dumpSignatureReport 是成员函数指针，不能作为 FROM_ADDRESS 的输入。
		static const int anchor{ 0 };
		if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
			| GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&anchor), &hSelf) && hSelf) {
			if (::GetModuleFileNameW(hSelf, self, MAX_PATH) > 0) {
				int cut{ -1 };
				for (int i{ 0 }; self[i]; ++i) if (self[i] == L'\\') cut = i;
				if (cut > 0) { self[cut + 1] = 0; pBeside = self; pBeside += L"r3nz_sig.log"; }
			}
		}
	}

	FILE* fp{ nullptr };
	if (haveTmp) ::_wfopen_s(&fp, pTmp.c_str(), L"w");
	if (!fp && !pLocal.empty()) ::_wfopen_s(&fp, pLocal.c_str(), L"w");
	if (!fp && !pBeside.empty()) ::_wfopen_s(&fp, pBeside.c_str(), L"w");
	if (!fp)
		return;

	std::fprintf(fp, "# R3nzSkin 进程内扫描报告\n");
	std::fprintf(fp, "# 模块基址: 0x%llX\n", static_cast<unsigned long long>(this->base));
	std::fprintf(fp, "# 必填缺失: %d  可选缺失: %d  整体: %s\n",
		this->missingRequired, this->missingOptional,
		this->searchComplete ? "COMPLETE" : "INCOMPLETE");

	// 【2026-12-04】报告必须同时覆盖两组特征码。
	//
	// 原实现只遍历 this->sigs（14 条），漏掉了 this->gameClientSig（SIG_GAMECLIENT）。
	// 后果：国服上 client 为空、DllAttach 走降级分支，此时唯一导出的报告里
	// 恰好没有"为什么 client 为空"那一条的直接证据（hits=0）。
	// 而 dumpSignatureReport 是 DLL 侧唯一的文件出口，漏了就只能盲猜。
	//
	// 另外：如果以后把 Search 的目标模块从主模块换成 LOLBase.dll，
	// Search(false) 那 14 条可能永远不会被调用，此时报告若不含 gameClientSig
	// 就变成整份空白。两条一起打，任何路径下报告都有内容。
	std::fprintf(fp, "# 说明: group=main 为主模块扫描组的 1 条（GameClient）；\n");
	std::fprintf(fp, "#       group=runtime 为运行时组的 14 条。hits 是本次现场重扫的命中数。\n\n");

	// 用地址反查名字，避免额外维护一张表
	const auto name_of = [](const offset_signature& sig) -> const char* {
		if (sig.offset == &offsets::global::GameClient) return "SIG_GAMECLIENT";
		if (sig.offset == &offsets::global::Player) return "SIG_PLAYER";
		else if (sig.offset == &offsets::global::ManagerTemplate_AIHero_) return "SIG_HEROLIST";
		else if (sig.offset == &offsets::global::ChampionManager) return "SIG_CHAMPIONMGR";
		else if (sig.offset == &offsets::global::ManagerTemplate_AIMinionClient_) return "SIG_MINIONLIST";
		else if (sig.offset == &offsets::global::ManagerTemplate_AITurret_) return "SIG_TURRETLIST";
		else if (sig.offset == &offsets::global::Riot__g_window) return "SIG_G_WINDOW";
		else if (sig.offset == &offsets::AIBaseCommon::CharacterDataStack) return "SIG_CHARDATASTACK";
		else if (sig.offset == &offsets::AIBaseCommon::SkinId) return "SIG_SKINID";
		else if (sig.offset == &offsets::MaterialRegistry::SwapChain) return "SIG_SWAPCHAIN";
		else if (sig.offset == &offsets::functions::CharacterDataStack__Push) return "SIG_DATASTACK_PUSH";
		else if (sig.offset == &offsets::functions::CharacterDataStack__Update) return "SIG_DATASTACK_UPDATE";
		else if (sig.offset == &offsets::functions::Riot__Renderer__MaterialRegistry__GetSingletonPtr) return "SIG_MATREGISTRY";
		else if (sig.offset == &offsets::functions::translateString_UNSAFE_DONOTUSE) return "SIG_TRANSLATESTR";
		else if (sig.offset == &offsets::functions::GetGoldRedirectTarget) return "SIG_GOLDREDIRECT";
		return "UNKNOWN";
	};

	const auto dump_group = [&](const char* group,
		const std::vector<offset_signature>& list) {
		for (const auto& sig : list) {
			const char* name{ name_of(sig) };

			std::fprintf(fp, "[%s] group=%s optional=%d resolved=%d\n",
				name, group, sig.optional ? 1 : 0, sig.resolved ? 1 : 0);

			if (sig.resolved) {
				const auto off{ *sig.offset };
				const auto abs{ off < this->base ? this->base + off : off };
				std::fprintf(fp, "  offset=0x%llX  abs=0x%llX\n",
					static_cast<unsigned long long>(off),
					static_cast<unsigned long long>(abs));
			} else {
				std::fprintf(fp, "  offset=0  (未找到)\n");
			}

			// 逐条码打印命中数，便于判断"哪条码失效、哪条码多命中"
			for (const auto& pattern : sig.pattern) {
				const auto all{ find_signature_all(nullptr, pattern.c_str()) };
				std::fprintf(fp, "  pattern \"%s\" hits=%zu\n",
					pattern.c_str(), all.size());
				for (size_t k = 0; k < all.size() && k < 8; ++k) {
					const auto rva{ static_cast<unsigned long long>(
						reinterpret_cast<std::uintptr_t>(all[k])
						- static_cast<std::uintptr_t>(this->base)) };
					std::fprintf(fp, "    hit[%zu] rva=0x%llX\n", k, rva);

					// 【2026-12-04 新增】把命中处的原始机器码打出来（前后各 16 字节）。
					//
					// 为什么必须在 DLL 里做：ACE 挡住外部读游戏内存（0xC0000022），
					// 进程内是唯一能拿到真实字节的地方。有了这 32 字节，
					// 就能在内存态下判断：
					//   · 这条码命中的是不是真正的目标函数（看上下文指令）
					//   · 国服版本相对外服改动了哪几个字节（对比已知外服码）
					// 没有它，"特征码失效"只能靠猜。
					const auto hit{ reinterpret_cast<const std::uint8_t*>(all[k]) };
					std::fprintf(fp, "      bytes:");
					for (int b = -16; b < 16; ++b) {
						// 用可读性保护：命中点可能接近节边界，
						// 但 find_signature_all 只在节内返回，且 base 已校验，
						// 这里只做保守的地址下限判断。
						const auto addr{ reinterpret_cast<std::uintptr_t>(hit) + b };
						if (b == 0) std::fprintf(fp, " |");
						if (addr < this->base) {
							std::fprintf(fp, " ??");
							continue;
						}
						std::fprintf(fp, " %02X", *reinterpret_cast<const std::uint8_t*>(addr));
					}
					std::fprintf(fp, "\n");
				}
			}
			std::fprintf(fp, "\n");
		}
	};

	// 两组都打：主模块组（GameClient）在前，运行时组在后。
	// 注意 searchComplete / missingRequired 只反映"最后一次 Search 的那一组"，
	// 这是既有语义，不改；报告里用 group 字段让读者自己区分。
	dump_group("main", this->gameClientSig);
	dump_group("runtime", this->sigs);

	// ===================================================================
	// 【2026-12-06 新增】从 SIG_PLAYER 的命中指令里直接读出
	// AIBaseCommon::CharacterDataStack 的字段偏移。
	//
	// 实现已抽成 Memory::recover_stack_offset_from_player_sig()（见下方），
	// 因为探针也要用它 —— 探针运行时 dumpSignatureReport 可能还没被调用。
	// ===================================================================
	{
		std::fprintf(fp, "\n# ===== SIG_PLAYER -> CharacterDataStack 偏移（从指令解析）=====\n");

		const auto off{ this->recover_stack_offset_from_player_sig(nullptr) };
		if (off > 0) {
			std::fprintf(fp, "  >>> CharacterDataStack offset = 0x%llX (%lld)  [APPLIED]\n",
				static_cast<unsigned long long>(off),
				static_cast<long long>(off));
			std::fprintf(fp, "  >>> offsets::AIBaseCommon::CharacterDataStack is now 0x%llX\n",
				static_cast<unsigned long long>(offsets::AIBaseCommon::CharacterDataStack));
		} else {
			std::fprintf(fp, "  (no usable imm32 recovered; see per-hit detail below)\n");
		}
	}

	// 【2026-12-04 新增】GameClient 没找到时，把"可能藏着它的地方"一并导出。
	//
	// 背景：SIG_GAMECLIENT 的外服码是
	//     mov rax,[rip+d] ; mov rdi,rdx ; cmp dword [rax+0Ch],2
	// 其中 +0Ch 正是 GameClient::game_state 的字段偏移（GameClient.hpp 的 PAD(0xC)），
	// 2 就是 GGameState_s::Running。所以这条码的语义是确定的，只是国服指令变了。
	//
	// 已有的可命中项里，SIG_CHAMPIONMGR 与 SIG_G_WINDOW 都指向真实的全局单例，
	// 但都不是 GameClient。真正能推进的是：把主模块里**所有** `cmp dword [reg+0Ch], 2`
	// 的形态扫出来，逐个给出 RVA 与上下文字节 —— 这是定位 GameClient 的强特征。
	std::fprintf(fp, "\n# ===== GameClient 定位线索 =====\n");
	std::fprintf(fp, "# 说明：GameClient::game_state 在对象 +0x0C，Running 的枚举值是 2。\n");
	std::fprintf(fp, "# 因此 \"83 78 0C 02\" / \"83 B8 ?? ?? ?? ?? 02\" 这类比较指令\n");
	std::fprintf(fp, "# 是 GameClient 用法的强特征。下列为全模块命中：\n\n");

	{
		// cmp dword ptr [rax+0Ch], 2      -> 83 78 0C 02
		// cmp dword ptr [rXX+disp32], 2   -> 83 B8/B9/... disp32 02
		static const char* const kProbes[] = {
			"83 78 0C 02",
		};
		for (const char* probe : kProbes) {
			const auto hits{ find_signature_all(nullptr, probe) };
			std::fprintf(fp, "probe \"%s\" hits=%zu\n", probe, hits.size());
			for (size_t k = 0; k < hits.size() && k < 8; ++k) {
				const auto h{ hits[k] };
				const auto rva{ static_cast<unsigned long long>(
					reinterpret_cast<std::uintptr_t>(h)
					- static_cast<std::uintptr_t>(this->base)) };
				std::fprintf(fp, "  rva=0x%llX  ctx:", rva);
				for (int b = -24; b < 16; ++b) {
					const auto addr{ reinterpret_cast<std::uintptr_t>(h) + b };
					if (b == 0) std::fprintf(fp, " |");
					if (addr < this->base) { std::fprintf(fp, " ??"); continue; }
					std::fprintf(fp, " %02X", *reinterpret_cast<const std::uint8_t*>(addr));
				}
				std::fprintf(fp, "\n");
			}
			std::fprintf(fp, "\n");
		}
	}

	// 【2026-12-04 新增·第二轮】全局写点扫描 —— 这才是找到 GameClient 的正路。
	//
	// 上一轮只扫了"使用点"（cmp dword [rax+0Ch],2）。那个点证明"某个对象被当作
	// GameClient 用"，但指令里**不含全局地址**，拿不到 offset。
	//
	// 真正能给出地址的是**写入点**：某个初始化函数把 new 出来的 GameClient
	// 存进全局变量，形如：
	//     mov [rip+disp], rax    ->  48 89 05 disp32
	//     mov [rip+disp], rcx    ->  48 89 0D disp32
	// 这条指令里的 disp32 直接就是 `全局变量地址 - (指令末地址)`，
	// 解出来就是 GameClient 槽位的 RVA，可以直接填进 offsets::global::GameClient。
	//
	// 全局写点会很多（正常），所以这里给出 RVA + 前 32 字节上下文，
	// 由人按"附近有 game_state 相关判断"这一特征挑选。
	// 同时打印每个写点的**目标 RVA**——那才是候选偏移值。
	std::fprintf(fp, "\n# ===== 全局写点扫描（找 GameClient 槽位）=====\n");
	std::fprintf(fp, "# 每条格式：写指令所在 RVA / 写入目标的 RVA（候选 offset） / 上下文\n");
	std::fprintf(fp, "# 挑法：目标 RVA 落在已解析单例附近，且上下文里出现 game_state 相关比较。\n\n");

	{
		struct Probe { const char* pat; const char* what; int dispAt; int insnLen; };
		static const Probe probs[] = {
			{ "48 89 05 ? ? ? ?", "mov [rip+d], rax", 3, 7 },
			{ "48 89 0D ? ? ? ?", "mov [rip+d], rcx", 3, 7 },
			{ "48 89 15 ? ? ? ?", "mov [rip+d], rdx", 3, 7 },
			{ "48 89 1D ? ? ? ?", "mov [rip+d], rbx", 3, 7 },
			{ "48 89 35 ? ? ? ?", "mov [rip+d], rsi", 3, 7 },
			{ "48 89 3D ? ? ? ?", "mov [rip+d], rdi", 3, 7 },
		};
		for (const auto& pr : probs) {
			const auto hits{ find_signature_all(nullptr, pr.pat) };
			std::fprintf(fp, "\nprobe \"%s\"  (%s)  hits=%zu\n",
				pr.pat, pr.what, hits.size());
			for (size_t k = 0; k < hits.size() && k < 40; ++k) {
				const auto h{ hits[k] };
				const auto insnRva{ static_cast<unsigned long long>(
					reinterpret_cast<std::uintptr_t>(h)
					- static_cast<std::uintptr_t>(this->base)) };
				const auto disp{ *reinterpret_cast<const std::int32_t*>(h + pr.dispAt) };
				// 目标绝对 RVA = 指令末地址 + disp
				const auto tgtRva{ static_cast<long long>(insnRva) + pr.insnLen + disp };
				std::fprintf(fp, "  insn=0x%llX -> target RVA=0x%llX  ctx:",
					insnRva, static_cast<unsigned long long>(tgtRva));
				for (int b = -8; b < 16; ++b) {
					const auto addr{ reinterpret_cast<std::uintptr_t>(h) + b };
					if (b == 0) std::fprintf(fp, " |");
					if (addr < this->base) { std::fprintf(fp, " ??"); continue; }
					std::fprintf(fp, " %02X", *reinterpret_cast<const std::uint8_t*>(addr));
				}
				std::fprintf(fp, "\n");
			}
		}
	}

	// 【2026-12-04 新增·第三轮】读写配对 —— 直接把 GameClient 槽位钉死。
	//
	// 上一步会产出几百个候选，单看挑不出来。真正能定论的是**配对**：
	//
	//   外服码:  mov rax,[rip+SLOT] ; mov rdi,rdx ; cmp dword [rax+0Ch], 2
	//            ^^^^ 读点            ^^^^^^^^^   ^^^^^^^^^^^^^^^^^^^^ 用点
	//   国服若内联或重排，"读点"与"用点"的间距会变，但两件事都还在。
	//
	// 所以：对每个 "cmp [rax+0Ch],2"，向前回溯最多 0x300 字节找最近的
	// `48 8B 0X disp32` 读全局指令，解出它读的槽位 RVA。
	// 这个方法只依赖"game_state 在 +0Ch"这一个从 GameClient.hpp 直接可读的事实，
	// 不依赖任何外部数据。
	std::fprintf(fp, "\n# ===== GameClient 槽位配对（读点 <-> game_state 比较）=====\n");
	std::fprintf(fp, "# 对每个 \"83 78 0C 02\" 向前回溯 0x300 字节找最近的 rip 相对读，\n");
	std::fprintf(fp, "# 解出的槽位 RVA 即候选。反复出现的那个就是 GameClient 槽位。\n\n");
	{
		const auto cmpHits{ find_signature_all(nullptr, "83 78 0C 02") };
		std::fprintf(fp, "cmp hits=%zu\n", cmpHits.size());

		for (size_t ci = 0; ci < cmpHits.size() && ci < 8; ++ci) {
			const auto cmpAt{ cmpHits[ci] };
			const auto cmpRva{ static_cast<unsigned long long>(
				reinterpret_cast<std::uintptr_t>(cmpAt)
				- static_cast<std::uintptr_t>(this->base)) };
			std::fprintf(fp, "\n[cmp @ rva=0x%llX]\n", cmpRva);

			constexpr int kBack{ 0x300 };
			bool found = false;
			for (int back = 1; back <= kBack && !found; ++back) {
				const auto p{ cmpAt - back };
				if (reinterpret_cast<std::uintptr_t>(p) < this->base) break;
				if (p[0] != 0x48 || p[1] != 0x8B) continue;
				const auto modrm{ p[2] };
				if ((modrm & 0xC7) != 0x05) continue;   // 仅 rip 相对

				const auto disp{ *reinterpret_cast<const std::int32_t*>(p + 3) };
				const auto readRva{ reinterpret_cast<std::uintptr_t>(p)
				                    - static_cast<std::uintptr_t>(this->base) };
				const auto slotRva{ static_cast<long long>(readRva) + 7 + disp };

				const char* reg{ (modrm == 0x05) ? "rax" : (modrm == 0x0D) ? "rcx" :
				                 (modrm == 0x15) ? "rdx" : (modrm == 0x1D) ? "rbx" :
				                 (modrm == 0x35) ? "rsi" : "rdi" };
				std::fprintf(fp, "  read @ rva=0x%llX  (距离 -0x%X)\n",
					static_cast<unsigned long long>(readRva), back);
				std::fprintf(fp, "    mov %s,[rip%+d]  ->  槽位 RVA = 0x%llX\n",
					reg, static_cast<int>(disp), static_cast<unsigned long long>(slotRva));
				std::fprintf(fp, "    read bytes:");
				for (int b = 0; b < 7; ++b) std::fprintf(fp, " %02X", p[b]);
				std::fprintf(fp, "\n");

				const auto slotAddr{ reinterpret_cast<const void*>(
					static_cast<std::uintptr_t>(this->base) + slotRva) };
				if (readable(slotAddr, sizeof(void*))) {
					const auto val{ *reinterpret_cast<const std::uintptr_t*>(slotAddr) };
					std::fprintf(fp, "    槽位当前值 = 0x%llX\n",
						static_cast<unsigned long long>(val));
					if (val > this->base &&
					    readable(reinterpret_cast<const void*>(val), 0x10)) {
						const auto gs{ *reinterpret_cast<const std::int32_t*>(val + 0xC) };
						std::fprintf(fp, "    -> 该对象 +0x0C = %d  %s\n", gs,
							(gs >= 0 && gs <= 5)
								? "(落在 GGameState 取值范围内!)"
								: "(不在枚举范围)");
					} else {
						std::fprintf(fp, "    -> 槽位值为空或不可读（可能尚未初始化）\n");
					}
				} else {
					std::fprintf(fp, "    槽位地址不可读\n");
				}
				found = true;
			}
			if (!found)
				std::fprintf(fp, "  向前 0x300 字节内没有 rip 相对读指令\n");
		}
	}

	// 【2026-12-04 新增·第四轮】直接用"读点 + 槽位内容"反查 GameClient。
	//
	// 前三轮都绕远了。真正直接的办法是：
	//   1. 扫全模块所有 `48 8B 0X <disp32>`（读全局槽位）
	//   2. 对每个命中，算出槽位地址，读它当前存的指针值
	//   3. 若该指针有效，读 ptr+0x0C 处的值
	//   4. **若这个值等于 2（Running），那这个槽位几乎必然是 GameClient**
	//
	// 这是"用事实验证"而不是"用模式猜测"：
	// game_state==2 只在真正进入对局时成立，随机指针撞上 2 的概率极低，
	// 而且还要同时满足"槽位可读、指针落在模块外、ptr+0x0C 可读"三个条件。
	//
	// 对局中跑这份报告，命中的那个槽位就是 offsets::global::GameClient。
	std::fprintf(fp, "\n# ===== GameClient 反查（读全局 + 验证 game_state==2）=====\n");
	std::fprintf(fp, "# 对每个 rip 相对读全局的指令，读槽位内容，再看 ptr+0x0C 是否 == 2。\n");
	std::fprintf(fp, "# game_state==2 就是 Running。命中项几乎必然是 GameClient。\n");
	std::fprintf(fp, "# 【重要】必须在**对局进行中**跑，否则 game_state 不会是 2。\n\n");

	// 先报告 ModuleHandle 与模块范围，便于判断后续地址是否合理
	{
		const auto hMod{ ::GetModuleHandleW(nullptr) };
		std::fprintf(fp, "GetModuleHandleW(nullptr) = 0x%llX\n",
			static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(hMod)));
		std::fprintf(fp, "this->base                = 0x%llX%s\n",
			static_cast<unsigned long long>(this->base),
			(this->base == reinterpret_cast<std::uintptr_t>(hMod)) ? "" : "  <== 不一致!");
		std::fprintf(fp, "模块名: ");
		{
			wchar_t nm[MAX_PATH]{};
			if (::GetModuleFileNameW(hMod, nm, MAX_PATH)) {
				// 只取文件名
				const wchar_t* leaf = ::wcsrchr(nm, L'\\');
				const wchar_t* show = leaf ? leaf + 1 : nm;
				char narrow[MAX_PATH]{};
				::WideCharToMultiByte(CP_ACP, 0, show, -1, narrow, MAX_PATH, nullptr, nullptr);
				std::fprintf(fp, "%s", narrow);
			} else {
				std::fprintf(fp, "(unknown)");
			}
		}
		std::fprintf(fp, "\n\n");
	}
	{
		struct ReadPat { const char* pat; int dispAt; int len; const char* reg; };
		static const ReadPat reads[] = {
			{ "48 8B 05 ? ? ? ?", 3, 7, "rax" },
			{ "48 8B 0D ? ? ? ?", 3, 7, "rcx" },
			{ "48 8B 15 ? ? ? ?", 3, 7, "rdx" },
			{ "48 8B 1D ? ? ? ?", 3, 7, "rbx" },
			{ "48 8B 35 ? ? ? ?", 3, 7, "rsi" },
			{ "48 8B 3D ? ? ? ?", 3, 7, "rdi" },
			{ "4C 8B 05 ? ? ? ?", 3, 7, "r8"  },
			{ "4C 8B 0D ? ? ? ?", 3, 7, "r9"  },
		};

		int candRunning = 0, candPlausible = 0, totalReads = 0;

		for (const auto& rp : reads) {
			const auto hits{ find_signature_all(nullptr, rp.pat) };
			for (size_t k = 0; k < hits.size(); ++k) {
				const auto h{ hits[k] };
				++totalReads;

				const auto disp{ *reinterpret_cast<const std::int32_t*>(h + rp.dispAt) };
				const auto insnRva{ static_cast<unsigned long long>(
					reinterpret_cast<std::uintptr_t>(h)
					- static_cast<std::uintptr_t>(this->base)) };
				const auto slotRva{ static_cast<long long>(insnRva) + rp.len + disp };

				// 槽位必须在主模块内，否则不是我们关心的全局变量
				if (slotRva < 0 || slotRva >= 0x10000000ll)
					continue;

				const auto slotAddr{ reinterpret_cast<const void*>(
					static_cast<std::uintptr_t>(this->base) + slotRva) };
				if (!readable(slotAddr, sizeof(void*)))
					continue;

				const auto val{ *reinterpret_cast<const std::uintptr_t*>(slotAddr) };
				// 【2026-12-04 修正】原来要求指针必须落在模块**之外**（堆上对象），
				// 这是错的：大量全局单例是**静态分配**，指针就指向模块内 .data/.bss。
				// 真机实测 512 条读指令最后只剩 1 个候选，就是这个条件筛掉的。
				//
				// 现在接受两种来源，但要求是个"像对象的地址"：
				//   · 模块内（.data/.bss 静态对象）
				//   · 堆上（new 出来的对象）
				// 判据只保留"可读 + 不为空 + 用户态范围"。
				if (val == 0 || val >= 0x00007FFFFFFFFFFFull)
					continue;
				if (val < 0x10000)
					continue;
				if (!readable(reinterpret_cast<const void*>(val), 0x10))
					continue;

				const auto gs{ *reinterpret_cast<const std::int32_t*>(val + 0xC) };
				if (gs < 0 || gs > 5)
					continue;

				const bool inModule{ val >= this->base && val < this->base + 0x10000000ull };

				++candPlausible;
				const bool isRunning{ gs == 2 };
				if (isRunning) ++candRunning;

				std::fprintf(fp,
					"  %sSLOT RVA=0x%llX  read@0x%llX  ptr=0x%llX(%s)  +0C=%d%s\n",
					isRunning ? "*** " : "    ",
					static_cast<unsigned long long>(slotRva),
					insnRva,
					static_cast<unsigned long long>(val),
					inModule ? "模块内" : "堆上",
					gs,
					isRunning ? "  <== Running，极可能是 GameClient" : "");
			}
		}

		std::fprintf(fp, "\n总计：读指令 %d 条，槽位值像对象的 %d 个，其中 +0C==2 的 %d 个\n",
			totalReads, candPlausible, candRunning);
		if (candRunning == 0) {
			std::fprintf(fp,
				"注意：+0C==2 一个都没有。可能原因：\n"
				"  1. 此刻不在对局中（game_state 只在真正进入对局后才是 2）\n"
				"  2. 上面那些 +0C 在 0/1/3/4/5 的候选里，有一个就是 GameClient，\n"
				"     只是当时不处于 Running 状态。**对局中重跑一次**再比对即可确认。\n");
		}

		// 同时把已解析的其它单例一并打印，便于交叉验证
		std::fprintf(fp, "\n已解析单例（供交叉参考）：\n");
		std::fprintf(fp, "  ChampionManager  offset=0x%llX\n",
			static_cast<unsigned long long>(offsets::global::ChampionManager));
		std::fprintf(fp, "  Riot__g_window   offset=0x%llX\n",
			static_cast<unsigned long long>(offsets::global::Riot__g_window));
		std::fprintf(fp, "  GameClient       offset=0x%llX %s\n",
			static_cast<unsigned long long>(offsets::global::GameClient),
			offsets::global::GameClient ? "" : "(未解析)");
		std::fprintf(fp,
			"\n提示：若上面某个候选的 SLOT RVA 与 GameClient 期望值接近，\n"
			"      或候选数量在 2 以内，基本可以直接填入 offsets::global::GameClient 试跑。\n");
	}

	// 【2026-12-04 新增·第五轮】GameClient 直接候选扫描。
	//
	// 外服码：48 8B 05 <d> 4C 8B FA 83 78 0C 02
	//         = mov rax,[rip+d] ; mov rdi,rdx ; cmp dword [rax+0Ch], 2
	//   注意 `4C 8B FA` 只是把 rdx 复制到 rdi（与语义无关的编译器产物），
	//   国服很可能换了寄存器或插入了别的指令。
	//
	// 因此真正稳定的骨架只有两段：
	//     mov reg,[rip+d]        （读 GameClient 槽位）
	//     其后 ~64 字节内出现 83 78 0C 02   （cmp [同reg+0Ch], 2）
	//
	// 这条扫描把"读全局"和"比较 +0C"在**距离上**绑定，比全局乱扫精确得多。
	std::fprintf(fp, "\n# ===== GameClient 骨架扫描（读全局 + 64B 内 cmp [reg+0Ch],2）=====\n\n");
	{
		struct RegPat { const char* pat; int modrm; const char* reg; };
		static const RegPat regs[] = {
			{ "48 8B 05 ? ? ? ?", 0x05, "rax" },
			{ "48 8B 0D ? ? ? ?", 0x0D, "rcx" },
			{ "48 8B 15 ? ? ? ?", 0x15, "rdx" },
			{ "48 8B 1D ? ? ? ?", 0x1D, "rbx" },
			{ "48 8B 35 ? ? ? ?", 0x35, "rsi" },
			{ "48 8B 3D ? ? ? ?", 0x3D, "rdi" },
		};

		// cmp dword [rax+0Ch],2 -> 83 78 0C 02 ；其余寄存器对应不同 modrm
		//   83 /7 [rax+0Ch] = 83 78 0C 02
		//   83 /7 [rcx+0Ch] = 83 79 0C 02
		//   ... 依次为 base=rax 0x78, rcx 0x79, rdx 0x7A, rbx 0x7B, rsi 0x76, rdi 0x7F
		static const unsigned char kCmpBase[8] = { 0,0,0,0,0,0,0,0 };

		int found = 0;
		for (const auto& rp : regs) {
			const auto hits{ find_signature_all(nullptr, rp.pat) };
			for (size_t i = 0; i < hits.size(); ++i) {
				const auto h{ hits[i] };
				// 在其后 64 字节内找 83 <modrm=0x78+reg 低3位> 0C 02
				const unsigned char cmpModrm{ (unsigned char)(0x78 | (rp.modrm & 0x07)) };
				for (int off = 0; off < 64; ++off) {
					const auto q{ h + 7 + off };
					if (q[0] != 0x83) continue;
					if (q[1] != cmpModrm) continue;
					if (q[2] != 0x0C) continue;
					if (q[3] != 0x02) continue;

					const auto disp{ *reinterpret_cast<const std::int32_t*>(h + 3) };
					const auto readRva{ static_cast<unsigned long long>(
						reinterpret_cast<std::uintptr_t>(h)
						- static_cast<std::uintptr_t>(this->base)) };
					const auto slotRva{ static_cast<long long>(readRva) + 7 + disp };
					const auto cmpRva{ static_cast<unsigned long long>(
						reinterpret_cast<std::uintptr_t>(q)
						- static_cast<std::uintptr_t>(this->base)) };

					std::fprintf(fp,
						"*** HIT reg=%s  read@0x%llX  slot RVA=0x%llX  cmp@0x%llX (距离 %d)\n",
						rp.reg, readRva,
						static_cast<unsigned long long>(slotRva), cmpRva, off);
					std::fprintf(fp, "      read bytes:");
					for (int b = 0; b < 7; ++b) std::fprintf(fp, " %02X", h[b]);
					std::fprintf(fp, "   cmp bytes: %02X %02X %02X %02X\n",
						q[0], q[1], q[2], q[3]);

					// 槽位有效性验证
					const auto slotAddr{ reinterpret_cast<const void*>(
						static_cast<std::uintptr_t>(this->base) + slotRva) };
					if (readable(slotAddr, sizeof(void*))) {
						const auto v{ *reinterpret_cast<const std::uintptr_t*>(slotAddr) };
						std::fprintf(fp, "      槽位值=0x%llX",
							static_cast<unsigned long long>(v));
						if (v && readable(reinterpret_cast<const void*>(v), 0x10)) {
							std::fprintf(fp, "  +0C=%d",
								*reinterpret_cast<const std::int32_t*>(v + 0xC));
						}
						std::fprintf(fp, "\n");
					}
					++found;
					break;
				}
			}
		}
		std::fprintf(fp, "\n命中 %d 条。这些就是 GameClient 的直接候选槽位 RVA。\n", found);
		(void)kCmpBase;
	}

	std::fclose(fp);
}

// 【2026-12-05 新增】GameClient 探针：单独成文件，便于多次快照对比。
//
// 为什么单独一个文件：主报告只在 Search 后写一次，那时还在加载界面。
// 这个探针在等待循环里多次调用，文件名带轮次，可以对比
// "加载界面 → 进入对局" 前后哪些槽位的 +0C 值发生了变化。
//
// 真正的 GameClient 判别特征：
//   · 加载界面时 +0C == 0
//   · 进入对局后 +0C == 2 (Running)
// 只有它会发生这个跳变。这是**动态验证**，比任何静态模式匹配都可靠。
static void dump_gameclient_probe(const void* self, FILE* fp, std::uintptr_t base) noexcept
{
	struct ReadPat { const char* pat; int modrm; const char* reg; };
	static const ReadPat reads[] = {
		{ "48 8B 05 ? ? ? ?", 0x05, "rax" },
		{ "48 8B 0D ? ? ? ?", 0x0D, "rcx" },
		{ "48 8B 15 ? ? ? ?", 0x15, "rdx" },
		{ "48 8B 1D ? ? ? ?", 0x1D, "rbx" },
		{ "48 8B 35 ? ? ? ?", 0x35, "rsi" },
		{ "48 8B 3D ? ? ? ?", 0x3D, "rdi" },
	};
	(void)self;

	// 【2026-12-05 修正】必须去重并统计"被引用次数"。
	//
	// 上一版每命中一条读指令就写一行，导致同一个槽位被写十几遍
	// （真机实测 0x1CDAEF8 出现 14 次）。这既让报告膨胀，
	// 也丢掉了一个极有价值的信号：**被多少处代码引用**。
	//
	// GameClient 这种核心单例会被大量函数读取（十几到几十处），
	// 而普通全局变量通常只有 1-2 处。refs 列可以直接用来排序候选。
	struct SlotInfo {
		std::uintptr_t ptr{ 0 };
		int value{ 0 };
		int refs{ 0 };
		bool readablePtr{ false };
	};
	std::map<std::uintptr_t, SlotInfo> slots;

	for (const auto& rp : reads) {
		const auto hits{ find_signature_all(nullptr, rp.pat) };
		for (size_t k = 0; k < hits.size(); ++k) {
			const auto h{ hits[k] };
			const auto disp{ *reinterpret_cast<const std::int32_t*>(h + 3) };
			const auto readRva{ reinterpret_cast<std::uintptr_t>(h) - base };
			const auto slotRva{ static_cast<long long>(readRva) + 7 + disp };
			if (slotRva < 0 || slotRva >= 0x10000000ll) continue;

			auto& info = slots[static_cast<std::uintptr_t>(slotRva)];
			info.refs += 1;

			// 只需读一次实际值；后续命中的是同一条读指令模式
			if (info.refs > 1) continue;

			const auto slotAddr{ reinterpret_cast<const void*>(base + slotRva) };
			if (!readable(slotAddr, sizeof(void*))) continue;

			const auto val{ *reinterpret_cast<const std::uintptr_t*>(slotAddr) };
			if (val == 0 || val < 0x10000 || val >= 0x00007FFFFFFFFFFFull) continue;

			info.ptr = val;
			if (!readable(reinterpret_cast<const void*>(val), 0x10)) continue;

			info.readablePtr = true;
			info.value = *reinterpret_cast<const std::int32_t*>(val + 0xC);
		}
	}

	// 输出：按 refs 降序（引用越多越像核心单例）
	// 格式：<slotRva> <+0C value> <ptr> <refs> <flags>
	std::vector<std::pair<std::uintptr_t, SlotInfo>> ordered;
	ordered.reserve(slots.size());
	for (const auto& kv : slots) {
		if (!kv.second.readablePtr) continue;   // 只输出指针可读的
		ordered.emplace_back(kv.first, kv.second);
	}
	std::sort(ordered.begin(), ordered.end(),
		[](const auto& a, const auto& b) { return a.second.refs > b.second.refs; });

	for (const auto& kv : ordered) {
		const auto& info = kv.second;
		const bool inModule{ info.ptr >= base && info.ptr < base + 0x10000000ull };
		const bool gsInRange{ info.value >= 0 && info.value <= 5 };
		std::fprintf(fp, "0x%llX %d 0x%llX %d %c%s\n",
			static_cast<unsigned long long>(kv.first),
			info.value,
			static_cast<unsigned long long>(info.ptr),
			info.refs,
			inModule ? 'M' : 'H',
			gsInRange ? "R" : "");
	}
}

void Memory::dumpGameClientProbe(const char* label) noexcept
{
	wchar_t tmp[MAX_PATH]{};
	if (!::GetTempPathW(MAX_PATH, tmp)) return;

	std::wstring path{ tmp };
	path += L"r3nz_gc_";
	{
		// label 是 ASCII 短串，手工转宽字符，不引入转换依赖
		for (const char* s = label; s && *s; ++s)
			path.push_back(static_cast<wchar_t>(*s));
	}
	path += L".txt";

	FILE* fp{ nullptr };
	if (::_wfopen_s(&fp, path.c_str(), L"w") != 0 || !fp) return;

	try {
		dump_gameclient_probe(nullptr, fp, this->base);
	} catch (...) {
		// 诊断代码绝不能影响宿主
	}

	std::fclose(fp);
}

// 【2026-12-04】轻量刷新 GameClient：只读已解析槽位，不扫任何特征码。
//
// 判据与 update() 里的 valid_slot 完全一致（0 = 未解析；过大视为非法），
// 这是硬要求：两份判定一旦不一致，就会去读 base+0（PE 头）并把它当成
// GameClient*，进而 0xc0000005 崩掉宿主。2026-12-03 已经踩过这个坑。
void Memory::refresh_client() noexcept
{
	try {
		const auto off{ offsets::global::GameClient };
		if (off == 0 || off >= 0x10000000ull) {
			// 偏移没解析出来，说明本轮特征码未命中。
			// 此时绝不能读 base+off，直接保持 null 让调用方继续等。
			this->client = nullptr;
			return;
		}

		if (this->base == 0)
			this->base = reinterpret_cast<std::uintptr_t>(::GetModuleHandle(nullptr));
		if (this->base == 0) {
			this->client = nullptr;
			return;
		}

		const auto slot{ reinterpret_cast<GameClient**>(this->base + off) };
		this->client = *slot;
	} catch (...) {
		this->client = nullptr;
	}
}

// 【2026-12-05 关键修复】轻量刷新全部运行时指针：只读已解析的槽位，不扫特征码。
//
// 真机事故（19:40 那局）：SIG_PLAYER 明明 hits=1（槽位 rva 0x1D13058），
// 但整局 localPlayer 一直是 nullptr，皮肤完全没反应。
//
// 根因：localPlayer 只在 Memory::update(gameClient=false) 里赋值，而
// update(false) 只有 Search(false) 会调。Search(false) 在进游戏时跑过一次，
// 那一刻 Player 槽位里还是空（对局没开始）；此后等待循环只调 refresh_client()，
// 它**只刷新 client，不刷新 Player**。
// 于是"槽位从空变成玩家对象"这件事从头到尾没有被读回来过。
//
// 现在：等待循环里的轻量刷新同时读 Player / heroList / minionList / turretList。
// 这些都是 O(1) 的槽位读取，不会再触发全模块扫描（那也是进游戏初期卡顿的来源）。
void Memory::refresh_runtime_pointers() noexcept
{
	const auto valid_slot = [this](std::uint64_t off) -> void** {
		if (off == 0 || off >= 0x10000000ull)
			return nullptr;
		if (this->base == 0)
			return nullptr;
		return reinterpret_cast<void**>(this->base + off);
	};

	const auto rd = [&](std::uint64_t off) -> void* {
		const auto p{ valid_slot(off) };
		if (!p)
			return nullptr;
		__try {
			return *p;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			return nullptr;
		}
	};

	// 【2026-12-06 修正】原来只在"原本为空"时补齐，这留下了一个死角：
	//
	//   localPlayer 一旦被赋成一个**非空但已失效**的指针（例如选人阶段的
	//   对象，进对局后被释放/换成另一个），`if (!this->localPlayer)` 就再也
	//   不会更新它。真机日志里 player=0x93B24020 的 RAW DUMP 全是浮点矩阵
	//   数据，正是这种"非空但错了"的情形 —— 探针在这个地址上扫 0x4000
	//   字节当然找不到模型名。
	//
	//   槽位读取是 O(1)，每 3 秒一次的成本可以忽略，所以这里改成**每次重读**。
	//   以槽位内容为准，而不是以手里的旧指针为准。
	//
	// 【2026-12-10 修正】但"每次重读"必须加一条前提：**槽位本身已解析**。
	//
	//   国服 SIG_HEROLIST / SIG_MINIONLIST / SIG_TURRETLIST 全部 hits=0，
	//   对应 offsets::global::* 是 0。此时 rd(0) 必然返回 nullptr，直接赋值
	//   会把 list_probe 好不容易装好的 heroList（真机实测 46 个英雄）清空。
	//   后果是 heroCount 在 46 与 0 之间每 3 秒摆动一次，而 render() 用
	//   "count 变了就调 init()" 做判据 —— 每次摆动都触发一次 init()。
	//   真机日志 pid=25232 里 22 秒 50 次 "render: calling init()" 正是这个。
	//
	//   所以：offset == 0 时**跳过赋值**，保留现有指针；只有真的解析到槽位
	//   才以槽位为准覆盖。这样既保住"非空但失效"的修复，又不会踩掉探针结果。
	if (offsets::global::Player != 0)
		this->localPlayer = static_cast<AIBaseCommon*>(rd(offsets::global::Player));
	if (offsets::global::ManagerTemplate_AIHero_ != 0)
		this->heroList = static_cast<ManagerTemplate<AIHero>*>(rd(offsets::global::ManagerTemplate_AIHero_));
	if (offsets::global::ManagerTemplate_AIMinionClient_ != 0)
		this->minionList = static_cast<ManagerTemplate<AIMinionClient>*>(rd(offsets::global::ManagerTemplate_AIMinionClient_));
	if (offsets::global::ManagerTemplate_AITurret_ != 0)
		this->turretList = static_cast<ManagerTemplate<AITurret>*>(rd(offsets::global::ManagerTemplate_AITurret_));
	if (!this->championManager && offsets::global::ChampionManager != 0)
		this->championManager = static_cast<ChampionManager*>(rd(offsets::global::ChampionManager));
}

// 目标地址所在的整段内存是否可读（长度 n 字节）
//
// 【为什么需要它】解算 RIP 相对取址时，`p + 7 + disp` 是由特征码决定的地址，
// 可能指向未映射页或只读保护之外。直接解引用会 0xc0000005，
// 而该异常会打断整个 Search 循环 —— 后果是"后面所有条目全部 resolved=0"，
// 真机上表现成"明明命中了却显示未找到"。
//
// 判据：同一 Region 内、非 NOACCESS、且带读取位。
// 注意不能只看 mbi.Protect：PAGE_EXECUTE 不含读权限。
static bool readable(const void* addr, size_t n) noexcept
{
	const auto a{ reinterpret_cast<std::uintptr_t>(addr) };
	MEMORY_BASIC_INFORMATION mbi{};
	if (!::VirtualQuery(addr, &mbi, sizeof(mbi)))
		return false;

	const DWORD prot{ mbi.Protect };
	if (prot & PAGE_NOACCESS)
		return false;
	if (mbi.State != MEM_COMMIT)
		return false;

	const bool readableProt{
		(prot & PAGE_READONLY) || (prot & PAGE_READWRITE) ||
		(prot & PAGE_WRITECOPY) || (prot & PAGE_EXECUTE_READ) ||
		(prot & PAGE_EXECUTE_READWRITE) || (prot & PAGE_EXECUTE_WRITECOPY) };
	if (!readableProt)
		return false;

	// 不能跨 Region：跨出去的下半段未必可读
	const auto regionEnd{ reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize };
	return a + n <= regionEnd;
}

// 【2026-12-05 关键诊断】Search 的耗时必须可观测。
//
// 真机日志里连续多个 pid 都只留下 "DllAttach before Search(true)" 这一行，
// 之后再无任何输出（连 dumpSignatureReport 都没写出）。这说明 Search(true)
// 没有返回过 —— 不是"返回了但没命中"，而是整个工作线程被它吃掉。
//
// 成因是 RETRY_MAX=8 轮 × (全模块逐节扫描 × N 条码) × 2s sleep。
// 国服 ACE 保护下的主模块节数量多、VirtualQuery 频繁失败，
// 单轮 ScanAll 的实测代价远高于外服，8 轮叠加就把线程锁死在这里，
// 后面的 hooks->install() 永远不会执行 —— 于是没有 Present 挂钩、
// 没有 ImGui、Insert 无反应，而日志停在 before 那一行。
//
// 本函数原样保留同步语义（无需调用方改写），但加了：
//   · 每轮开始/结束的心跳（带 attempt 序号与耗时毫秒）
//   · 整体预算：超过 kBudgetMs 后不再进入下一轮重试
// 这样即便特征码全灭，Search 也会在有限时间内返回，让渲染链继续往下走。
// ===========================================================================
// 【2026-12-05 新增】形状兜底搜索（shape fallback）
//
// 背景：真机报告（artifacts/r3nz_sig_20261205_1548.log）实测国服上
//     SIG_PLAYER    hits=0
//     SIG_HEROLIST  hits=0
//     SIG_SKINID    hits=0
// 而这三条是换肤的硬前提（没有 localPlayer 就没有可写入的对象）。
//
// 为什么完整特征码在国服必然失效：每条码是 6~40 字节的**精确字节串**。
// 国服重新编译后寄存器分配与内联都变了，精确长串几乎不可能存活。
// 以 SIG_PLAYER 为例：
//     48 8B 3D ? ? ? ? 48 3B CF
//     mov rdi,[rip+disp] ; cmp rcx,rdi
// 其中真正有语义的只有「rip 相对 64 位加载」这个**形状**，
// 目标寄存器（rdi/rcx）恰恰是重编译最容易改的部分。
//
// 所以这里不再要求精确串，而是按形状找候选，再用**结构判据**排序：
//   · 槽位必须落在主模块的数据节内
//   · 槽位内容必须是堆指针（对象是 new 出来的）
//   · 指向对象的 +0xC 必须是 0..5 的小枚举（game_state）
//   · 引用次数：玩家全局被多处引用，但远少于 swapchain / materialRegistry
//
// 注意：这只是**候选集**，不是结论。真机上必须用"跨对局指针变化"来定论
// （localPlayer 每局重新分配，单例不会），见 docs/14。
// ===========================================================================

// 扫描所有 `mov reg,[rip+disp32]` 形状，返回解出的槽位 RVA → 引用次数。
//
// 【2026-12-05 收紧】两处必须限制，否则这个函数会变成性能陷阱：
//
// 1. 槽位必须落在**数据节**（可读写、非可执行），不能只判断"在模块范围内"。
//    指令里 `48 8B` 形状在代码节里到处都是（很多是 `mov rax,[rip+...]`
//    读常量池或跳转表），若一律接受，会向 map 插入数十万条伪槽位，
//    后续 pick_player_like_slot 逐个 VirtualQuery 会把工作线程拖死。
//
// 2. map 条目数设上限。即使加了数据节过滤，异常样本下仍可能过万，
//    超过上限就停止收集 —— 我们要的是"像全局对象指针的那几十个"，
//    不是完整索引。
static void collect_rip_load_slots(std::map<std::uintptr_t, int>& out) noexcept
{
	constexpr std::size_t kMaxSlots{ 4096 };

	const auto module{ ::GetModuleHandleW(nullptr) };
	if (!module)
		return;

	const auto dosHeader{ reinterpret_cast<PIMAGE_DOS_HEADER>(module) };
	if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE)
		return;
	const auto ntHeaders{ reinterpret_cast<PIMAGE_NT_HEADERS>(
		reinterpret_cast<std::uint8_t*>(module) + dosHeader->e_lfanew) };
	if (ntHeaders->Signature != IMAGE_NT_SIGNATURE)
		return;

	const auto base{ reinterpret_cast<std::uint8_t*>(module) };
	const auto baseAddr{ reinterpret_cast<std::uintptr_t>(module) };
	const auto sectionCount{ ntHeaders->FileHeader.NumberOfSections };
	const auto section{ IMAGE_FIRST_SECTION(ntHeaders) };

	// 先算出所有"数据节"的 [起始, 结束) 区间，用于校验槽位落点。
	struct range_t { std::uintptr_t lo, hi; };
	std::vector<range_t> dataRanges;
	dataRanges.reserve(sectionCount);
	for (auto k{ 0u }; k < sectionCount; ++k) {
		const auto& sec{ section[k] };
		const bool writable{ (sec.Characteristics & IMAGE_SCN_MEM_WRITE) != 0 };
		const bool executable{ (sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0 };
		if (!writable || executable)
			continue;
		std::uint32_t size{ sec.Misc.VirtualSize };
		if (sec.SizeOfRawData > size)
			size = sec.SizeOfRawData;
		if (size == 0)
			continue;
		dataRanges.push_back({ baseAddr + sec.VirtualAddress,
			baseAddr + sec.VirtualAddress + size });
	}

	const auto inDataRange = [&dataRanges](std::uintptr_t addr) noexcept {
		for (const auto& r : dataRanges)
			if (addr >= r.lo && addr + sizeof(void*) <= r.hi)
				return true;
		return false;
	};

	for (auto k{ 0u }; k < sectionCount; ++k) {
		const auto& sec{ section[k] };
		const bool codeLike{ (sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0
			|| (sec.Characteristics & IMAGE_SCN_CNT_CODE) != 0 };
		if (!codeLike)
			continue;

		const auto bytes{ base + sec.VirtualAddress };
		std::uint32_t size{ sec.Misc.VirtualSize };
		if (sec.SizeOfRawData > size)
			size = sec.SizeOfRawData;
		if (size < 8)
			continue;

		for (std::uint32_t i{ 0 }; i + 7 < size; ++i) {
			// 48 8B <modrm> <disp32>，modrm 的 mod=00 且 rm=101 才是 rip 相对
			if (bytes[i] != 0x48 || bytes[i + 1] != 0x8B)
				continue;
			if ((bytes[i + 2] & 0xC7) != 0x05)
				continue;

			const auto disp{ *reinterpret_cast<const std::int32_t*>(bytes + i + 3) };
			const auto insnEnd{ reinterpret_cast<std::uintptr_t>(bytes + i + 7) };
			const auto slot{ insnEnd + static_cast<std::intptr_t>(disp) };

			// 只接受落在数据节内的槽位（这才是全局变量）
			if (!inDataRange(slot))
				continue;

			++out[slot - baseAddr];

			if (out.size() >= kMaxSlots) {
				r3nz_hb::logv("shape fallback: slot cap reached", "n",
					static_cast<long long>(out.size()));
				return;
			}
		}
	}
}

// 在候选槽位里挑出"像玩家对象"的：堆指针 + 小枚举 game_state。
static std::uint64_t pick_player_like_slot(std::uintptr_t base,
	std::uintptr_t excludeA, std::uintptr_t excludeB,
	const std::map<std::uintptr_t, int>& slots) noexcept
{
	std::uint64_t best{ 0 };
	int bestScore{ -1 };

	for (const auto& kv : slots) {
		const auto rva{ kv.first };
		const auto refs{ kv.second };

		// 已被其它特征码占用的槽位不再重复考虑
		if (rva == excludeA || rva == excludeB)
			continue;

		const auto slotAddr{ base + rva };
		if (!readable(reinterpret_cast<const void*>(slotAddr), sizeof(void*)))
			continue;

		const auto val{ *reinterpret_cast<const std::uintptr_t*>(slotAddr) };
		if (val < 0x10000u || val >= 0x00007FFFFFFFFFFFull)
			continue;
		if (!readable(reinterpret_cast<const void*>(val), 0x10))
			continue;

		const auto state{ *reinterpret_cast<const std::int32_t*>(val + 0xC) };
		if (state < 0 || state > 5)
			continue;

		// 玩家全局特征：被多处引用，但不如 swapchain/材质注册表那么热。
		// 用"接近 8~24 次引用"作为偏好，state 越小越像（未开局时是 0）。
		const int score{ (refs >= 4 && refs <= 40 ? 200 : 0) - std::abs(state) * 10 + refs };
		if (score > bestScore) {
			bestScore = score;
			best = rva;
		}
	}

	return best;
}

void Memory::Search(bool gameClient)
{
	using namespace std::chrono_literals;

	// 整体预算。单轮扫描在国服实测约 1~3 秒，留 8 轮余量但设上限，
	// 保证最坏情况也不会把工作线程卡死。
	constexpr long long kBudgetMs{ 25000 };

	// 【2026-12-05 回归修复】runtime 组只扫一轮。
	//
	// 上一轮为了消除"进游戏初期卡顿"，把 DllAttach 里那次补跑的
	// Search(false) 改成默认关闭。副作用：14 条 runtime 特征码
	// （含 SIG_PLAYER）**一次都没有被扫过**，resolved 保持初值 0、
	// offset 保持 0，于是 localPlayer 永远为 null，换肤完全失效。
	// 报告里 SIG_PLAYER 仍是 hits=1，那是因为 dumpSignatureReport()
	// 会现场重扫一遍再打印命中数 —— 它反映的是"现在能命中"，
	// 不是"扫描时命中了"，所以 hits 与 resolved 看起来自相矛盾。
	//
	// 正确做法不是恢复那个 25 秒扫描，而是让 runtime 组**扫一轮就收**：
	// 特征码在进程生命周期内是确定性的（模块映像不会变），
	// 重试 8 轮只是在等一个永远不会变的结果，纯属浪费 CPU。
	// 保留重试只对 gameClient 组有意义：它等的是"对局开始"这种状态变化。
	const std::int32_t maxAttempts{ gameClient ? RETRY_MAX : 1 };

	const auto t0{ std::chrono::steady_clock::now() };
	const auto elapsedMs = [&t0]() -> long long {
		return static_cast<long long>(
			std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - t0).count());
	};

	r3nz_hb::logv("Search enter", "gameClient", gameClient ? 1 : 0);

	try {
		this->base = reinterpret_cast<std::uintptr_t>(::GetModuleHandle(nullptr));
		auto& signatureToSearch{ (gameClient ? this->gameClientSig : this->sigs) };

		for (auto& sig : signatureToSearch) {
			*sig.offset = 0;
			sig.attempted = false;
			sig.resolved = false;
		}

		this->missingRequired = 0;
		this->missingOptional = 0;
		this->searchComplete = false;

		// A4: 有上限的重试；A5: 逐条独立降级，一条失败不再阻塞其余
		for (std::int32_t attempt{ 0 }; attempt < maxAttempts; ++attempt) {
			// 预算检查：超时就带着当前结果返回，绝不无限拖住工作线程。
			if (attempt > 0 && elapsedMs() > kBudgetMs) {
				r3nz_hb::logv("Search budget exhausted", "attempt", attempt);
				break;
			}

			r3nz_hb::logv("Search attempt begin", "attempt", attempt);
			bool allDone{ true };

			for (auto& sig : signatureToSearch) {
				if (sig.resolved)
					continue;

				for (auto& pattern : sig.pattern) {
					auto address{ find_signature(nullptr, pattern.c_str()) };

					if (!address) {
						// A4: 不再弹 MessageBoxA —— 全屏下它不可见，表现为卡死。
						// 缺失的具体条目由 dumpSignatureReport() 统一导出，此处不逐条打日志。
						continue;
					}

					// 【2026-12-04 修正（关键）】分辨率解算必须按"指令形状"判断，
					// 不能只信 sig.read / sig.relative 这两个标志。
					//
					// 实测（真机报告 pid 未知，2026-12-04 21:20）：
					//   SIG_CHAMPIONMGR  命中的是 `48 8B 0D <disp32>`，标志却是 relative=true
					//   SIG_CHARDATASTACK 命中的是 `48 8D 8D <disp32>`，标志 read=true
					// 按标志走会做错事：
					//   · read=true 会对 `48 8D` 的立即数当指针解引用 —— 那是 lea 的偏移，
					//     不是地址，解引用它就是访问任意地址，直接 0xc0000005 抛异常。
					//   · 一旦抛异常，整个 Search 跳进 catch，**后面所有条目全部保持
					//     resolved=0**，这正是"5 条命中了却都显示未解析"的原因。
					//
					// 现在的顺序：先看指令首字节，按真实指令形态解算；
					// 只有无法从形状判断时，才退回标志位。
					{
						const auto* p{ address };
						const bool ripLoad{        // 48 8B 05/0D/15/1D/35/3D <disp32>：取 [rip+disp]
							p[0] == 0x48 &&
							(p[1] == 0x8B) &&
							((p[2] & 0xC7) == 0x05) };
						const bool leaRip{         // 48 8D 05/0D/... <disp32>：lea reg,[rip+disp]
							p[0] == 0x48 &&
							(p[1] == 0x8D) &&
							((p[2] & 0xC7) == 0x05) };
						const bool leaStack{       // 48 8D 8D/85/95/... <disp32>：lea reg,[rbp/rsp+disp]
							// 这类码指向的是栈上局部变量，**不产生可用的全局地址**。
							// 只记录命中点本身，不做任何解引用。
							p[0] == 0x48 &&
							(p[1] == 0x8D) &&
							((p[2] & 0xC0) == 0x80) };
						const bool callRel{        // E8 <disp32>
							p[0] == 0xE8 };

						if (ripLoad) {
							// 【2026-12-04 修正（第二次）】
							// `48 8B 0D <disp32>` 是 `mov rcx,[rip+disp]`，即读一个全局槽位。
							//
							// 这里有两种语义，必须按 sig.read 区分，不能一律解引用：
							//   · 语义 A（槽位地址）：我们要的是"全局变量本身的位置"，
							//     即 p+7+disp，不解引用。SIG_CHAMPIONMGR 属于这类。
							//   · 语义 B（槽位内容）：全局变量里存着对象指针，要取出指针值。
							//
							// 上一版一律走 B，结果 SIG_CHAMPIONMGR 读出运行时堆指针
							// 再减 base，得到 0xFFFFFFFEEC130270 这种负数（真机实测）。
							//
							// 现在：read=true 才取内容，否则取地址。两路都做可读性校验。
							const auto disp{ *reinterpret_cast<const std::int32_t*>(p + 3) };
							const auto slotPtr{ p + 7 + disp };
							if (sig.read && readable(slotPtr, sizeof(void*))) {
								address = const_cast<std::uint8_t*>(
									*reinterpret_cast<const std::uint8_t* const*>(slotPtr));
							} else {
								address = const_cast<std::uint8_t*>(slotPtr);
							}
						} else if (leaRip) {
							// lea 得到的是地址本身，不解引用（原实现 read=true 的错误就在这）
							const auto disp{ *reinterpret_cast<const std::int32_t*>(p + 3) };
							address = const_cast<std::uint8_t*>(p + 7 + disp);
						} else if (callRel) {
							const auto disp{ *reinterpret_cast<const std::int32_t*>(p + 1) };
							address = const_cast<std::uint8_t*>(p + 5 + disp);
						} else if (leaStack) {
							// 栈上局部变量：没有全局意义。保留命中点地址，
							// 让上层看到"这条码命中了"，但不当作可用偏移去解引用。
							// （这两条在国服实际用途待确认，见 docs/06 §16.8）
							address = const_cast<std::uint8_t*>(p);
						} else if (sig.read) {
							// 形状无法判断时，才退回标志位
							address = *reinterpret_cast<std::uint8_t**>(address + (pattern.find_first_of('?') / 3));
						} else if (sig.relative) {
							const auto disp{ *reinterpret_cast<const std::int32_t*>(p + 3) };
							address = const_cast<std::uint8_t*>(p + 7 + disp);
						}
					}

					// 统一在整数域里做偏移运算，避免 uint8_t* 与整数混合加减
					// 带来的实现定义行为（`address -= this->base` 就是这种写法）。
					auto value{ reinterpret_cast<std::uintptr_t>(address) };

					if (sig.sub_base)
						value -= this->base;

					value += static_cast<std::intptr_t>(sig.additional);

					// 必须是 uintptr_t 而不是 uint32_t：
					// sig.offset 是 uint64_t*，而 value 是 64 位。
					// sub_base=true 的条目存 RVA（能放进 32 位），
					// 但 sub_base=false 的条目（SKINID / SWAPCHAIN / CHARDATASTACK /
					// DataStack_Push / MaterialRegistry 等）存的是**绝对地址**，
					// 游戏基址为 0x140000000 / 0x180000000，截断成 32 位后地址完全错误。
					// 原写法触发 C4311/C4302，且会让这些条目解析出错误地址。
					*sig.offset = value;
					// 【2026-12-04 修正】原来用 `value != 0` 判断是否解析成功。
					// 这个判据在两种情况会误判为"未解析"，即使码确实命中了：
					//   1. 非 sub_base 条目在 `additional` 为负、恰好抵消到 0；
					//   2. 命中点算出的偏移本身合法为 0（罕见但非不可能）。
					// 正确判据是"找到了地址" —— 能走到这一行就说明 address 非空。
					// 报告里 still 区分显示 offset=0，但 resolved 反映真实命中情况。
					sig.resolved = true;
					if (sig.resolved)
						break;
				}

				sig.attempted = true;

				if (!sig.resolved) {
					if (sig.optional)
						++this->missingOptional;
					else
						++this->missingRequired;
					allDone = false;
				}
			}

			r3nz_hb::logv("Search attempt done", "missRequired", this->missingRequired);
			if (allDone)
				break;

			if (attempt + 1 < maxAttempts)
				std::this_thread::sleep_for(2s);

			// 【2026-12-05】重试前把计数器归零。
			// 原实现在循环外只清一次，于是每轮失败都把同一组缺失再累加一遍：
			// 真机日志里 missRequired 是 10/20/30/40... 而实际只有 10 条缺失。
			// 报告里的"必填缺失"因此完全失真，会误导后续补国服特征码的判断。
			this->missingRequired = 0;
			this->missingOptional = 0;
		}

		r3nz_hb::logv("Search loop exit", "elapsedMs", elapsedMs());

		// ===================================================================
		// 【2026-12-05 新增】形状兜底：完整特征码失效时，用结构判据找回关键偏移
		//
		// 只在 runtime 组（gameClient == false）执行，且只补**当前仍为空**的条目。
		// 绝不覆盖已经命中的结果 —— 精确码永远优先于形状推断。
		// ===================================================================
		if (!gameClient) {
			// 【2026-12-05】形状兜底默认**关闭**，需显式开启。
			//
			// 原因：它选出的是"结构上像玩家对象"的槽位，不是实证结果。
			// 一旦选错，localPlayer 就是野指针，而所有写入都发生在 Present
			// 回调里 —— 那会直接崩游戏。在真机确认候选正确之前，
			// 绝不能让它默认接管 offsets::global::Player。
			//
			// 开启方式：游戏目录放一个 r3nz_shape_fallback 空文件。
			// 开启后重点看日志里的 SIG_PLAYER candidate 与 Hooks::init playerVerified：
			//   playerVerified=1 说明候选真的指向一个英雄对象，可用
			//   playerVerified=0 说明候选是错的，必须换下一个
			bool shapeEnabled{ false };
			{
				wchar_t self[MAX_PATH]{};
				HMODULE hSelf{ nullptr };
				static const int anchor{ 0 };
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
						::lstrcatW(flag, L"r3nz_shape_fallback");
						shapeEnabled = (::GetFileAttributesW(flag) != INVALID_FILE_ATTRIBUTES);
					}
				}
			}

			const bool needPlayer{ offsets::global::Player == 0 };
			if (needPlayer && shapeEnabled) {
				std::map<std::uintptr_t, int> slots;
				collect_rip_load_slots(slots);
				r3nz_hb::logv("shape fallback: rip-load slots collected", "n",
					static_cast<long long>(slots.size()));

				const auto playerRva{ pick_player_like_slot(
					this->base,
					static_cast<std::uintptr_t>(offsets::global::ChampionManager),
					static_cast<std::uintptr_t>(offsets::global::Riot__g_window),
					slots) };

				if (playerRva != 0) {
					offsets::global::Player = playerRva;
					r3nz_hb::logv("shape fallback: SIG_PLAYER candidate", "rva",
						static_cast<long long>(playerRva));
				} else {
					r3nz_hb::log("shape fallback: no viable SIG_PLAYER candidate");
				}
			} else if (needPlayer && !shapeEnabled) {
				r3nz_hb::log("shape fallback: disabled (enable with r3nz_shape_fallback)");
			}
		}

		this->searchComplete = (this->missingRequired == 0);
		// A4: 整组失败只置位、不杀进程；具体缺失条目由 dumpSignatureReport() 导出，
		// 由上层（DllAttach）决定降级还是退出。此处不再记录日志。

		this->update(gameClient);
	} catch (const std::exception& e) {
		// A4: 异常也不弹框。记录后置为未完成，由上层处理
		( void )e;
		this->searchComplete = false;
	} catch (...) {
		this->searchComplete = false;
	}
}
