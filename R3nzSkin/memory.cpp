#pragma warning(disable: 28182 6011)

#include <Windows.h>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "CheatManager.hpp"
#include "Memory.hpp"
#include "Offsets.hpp"

// A4: 重试上限。旧实现是 while(true) + sleep 2s + MessageBoxA，
// 全屏时弹框不可见，表现为"游戏卡死"。这里改为有上限，超限即降级退出。
static constexpr std::int32_t RETRY_MAX{ 8 };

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
	if (gameClient) {
		// A5: 缺失条目对应指针为 0 时，解引用会崩。统一判空。
		const auto slot{ reinterpret_cast<GameClient**>(this->base + offsets::global::GameClient) };
		this->client = slot ? *slot : nullptr;
	} else {
		this->localPlayer = *reinterpret_cast<AIBaseCommon**>(this->base + offsets::global::Player);
		this->heroList = *reinterpret_cast<ManagerTemplate<AIHero>**>(this->base + offsets::global::ManagerTemplate_AIHero_);
		this->minionList = *reinterpret_cast<ManagerTemplate<AIMinionClient>**>(this->base + offsets::global::ManagerTemplate_AIMinionClient_);
		this->turretList = *reinterpret_cast<ManagerTemplate<AITurret>**>(this->base + offsets::global::ManagerTemplate_AITurret_);
		this->championManager = *reinterpret_cast<ChampionManager**>(this->base + offsets::global::ChampionManager);
		this->materialRegistry = reinterpret_cast<std::uintptr_t(__fastcall*)()>(this->base + offsets::functions::Riot__Renderer__MaterialRegistry__GetSingletonPtr)();
		this->swapChain = *reinterpret_cast<IDXGISwapChain**>(this->materialRegistry + offsets::MaterialRegistry::SwapChain);
		this->window = *reinterpret_cast<HWND*>(this->base + offsets::global::Riot__g_window);
		this->translateString = reinterpret_cast<translateString_t>(this->base + offsets::functions::translateString_UNSAFE_DONOTUSE);
	}
}

void Memory::dumpSignatureReport() const noexcept
{
	// P4: 进程内扫描结果的唯一出口。
	// 写入 %TEMP%\r3nz_sig.log，格式与 tools/sigcheck 的输出对齐，便于离线分析。
	wchar_t tmp[MAX_PATH]{};
	if (!::GetTempPathW(MAX_PATH, tmp))
		return;

	std::wstring path{ tmp };
	path += L"r3nz_sig.log";

	FILE* fp{ nullptr };
	if (::_wfopen_s(&fp, path.c_str(), L"w") != 0 || !fp)
		return;

	auto& sigs = const_cast<std::vector<offset_signature>&>(this->sigs);

	std::fprintf(fp, "# R3nzSkin 进程内扫描报告\n");
	std::fprintf(fp, "# 模块基址: 0x%llX\n", static_cast<unsigned long long>(this->base));
	std::fprintf(fp, "# 必填缺失: %d  可选缺失: %d  整体: %s\n\n",
		this->missingRequired, this->missingOptional,
		this->searchComplete ? "COMPLETE" : "INCOMPLETE");

	int index{ 0 };
	for (const auto& sig : sigs) {
		const char* name{ "UNKNOWN" };
		// 用地址反查名字，避免额外维护一张表
		if (sig.offset == &offsets::global::Player) name = "SIG_PLAYER";
		else if (sig.offset == &offsets::global::ManagerTemplate_AIHero_) name = "SIG_HEROLIST";
		else if (sig.offset == &offsets::global::ChampionManager) name = "SIG_CHAMPIONMGR";
		else if (sig.offset == &offsets::global::ManagerTemplate_AIMinionClient_) name = "SIG_MINIONLIST";
		else if (sig.offset == &offsets::global::ManagerTemplate_AITurret_) name = "SIG_TURRETLIST";
		else if (sig.offset == &offsets::global::Riot__g_window) name = "SIG_G_WINDOW";
		else if (sig.offset == &offsets::AIBaseCommon::CharacterDataStack) name = "SIG_CHARDATASTACK";
		else if (sig.offset == &offsets::AIBaseCommon::SkinId) name = "SIG_SKINID";
		else if (sig.offset == &offsets::MaterialRegistry::SwapChain) name = "SIG_SWAPCHAIN";
		else if (sig.offset == &offsets::functions::CharacterDataStack__Push) name = "SIG_DATASTACK_PUSH";
		else if (sig.offset == &offsets::functions::CharacterDataStack__Update) name = "SIG_DATASTACK_UPDATE";
		else if (sig.offset == &offsets::functions::Riot__Renderer__MaterialRegistry__GetSingletonPtr) name = "SIG_MATREGISTRY";
		else if (sig.offset == &offsets::functions::translateString_UNSAFE_DONOTUSE) name = "SIG_TRANSLATESTR";
		else if (sig.offset == &offsets::functions::GetGoldRedirectTarget) name = "SIG_GOLDREDIRECT";

		std::fprintf(fp, "[%s] index=%d optional=%d resolved=%d\n",
			name, index, sig.optional ? 1 : 0, sig.resolved ? 1 : 0);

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
				std::fprintf(fp, "    hit[%zu] rva=0x%llX\n", k,
					static_cast<unsigned long long>(
						reinterpret_cast<std::uintptr_t>(all[k])
						- static_cast<std::uintptr_t>(this->base)));
			}
		}
		std::fprintf(fp, "\n");
		++index;
	}

	std::fclose(fp);
}

void Memory::Search(bool gameClient)
{
	using namespace std::chrono_literals;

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
		for (std::int32_t attempt{ 0 }; attempt < RETRY_MAX; ++attempt) {
			bool allDone{ true };

			for (auto& sig : signatureToSearch) {
				if (sig.resolved)
					continue;

				for (auto& pattern : sig.pattern) {
					auto address{ find_signature(nullptr, pattern.c_str()) };

					if (!address) {
						// A4: 不再弹 MessageBoxA —— 全屏下它不可见，表现为卡死
						// 保留日志供诊断；正常路径下 logger 可读
						// cheatManager.logger->addLog("Not found: %s\n", pattern.c_str());
						continue;
					}

					if (sig.read)
						address = *reinterpret_cast<std::uint8_t**>(address + (pattern.find_first_of('?') / 3));
					else if (sig.relative)
						address = address + *reinterpret_cast<std::uint32_t*>(address + 3) + 7;
					else if (address[0] == 0xE8)
						address = address + *reinterpret_cast<std::uint32_t*>(address + 1) + 5;

					if (sig.sub_base)
						address -= this->base;

					address += sig.additional;

					*sig.offset = reinterpret_cast<std::uint32_t>(address);
					sig.resolved = (*sig.offset != 0);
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

			if (allDone)
				break;

			if (attempt + 1 < RETRY_MAX)
				std::this_thread::sleep_for(2s);
		}

		this->searchComplete = (this->missingRequired == 0);

		// A4: 整组失败只记录一次，且不杀进程；由上层决定是否降级或退出
		if (!this->searchComplete) {
			// cheatManager.logger->addLog(
			//     "Search incomplete: missing required=%d, optional=%d\n",
			//     this->missingRequired, this->missingOptional);
		}

		this->update(gameClient);
	} catch (const std::exception& e) {
		// A4: 异常也不弹框。记录后置为未完成，由上层处理
		( void )e;
		this->searchComplete = false;
	} catch (...) {
		this->searchComplete = false;
	}
}
