#pragma warning(disable : 6011)

#include <Windows.h>
#include <ShlObj.h>
#include <cinttypes>
#include <filesystem>
#include <string>

#include "fnv_hash.hpp"
#include "imgui/imgui.h"
#include "imgui/imgui_impl_dx11.h"
#include "imgui/imgui_impl_win32.h"
#include "window_class.hpp"
#include "vmt_smart_hook.hpp"

#include "CheatManager.hpp"
#include "Hooks.hpp"
#include "Memory.hpp"
#include "heartbeat.hpp"
#include "SDK/AIBaseCommon.hpp"
#include "SDK/GameState.hpp"

LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// 【2026-12-07】判断指针是否指向已提交且可读的内存（定义在文件末尾）。
// 前置声明放在这里：render() 与多个 verify_* 都早于其定义就用到它。
bool is_readable_pointer(const void* p, std::size_t need = 0x10) noexcept;

// 【2027-01-02 issue #5】heroList 实证校验（定义在 Hooks::init 之前）。
// heal_others_if_drifted（漂移看护的队友/敌人段）定义在它前面，先声明。
static bool verify_hero_list(ManagerTemplate<AIHero>* list, std::uintptr_t base) noexcept;

// 【2026-12-06 删除】testFunc() 原本是 F7 触发的调试输出。
//
// 它没有任何判空：minions 为 nullptr 时 `minions->length` 立刻访问冲突；
// get_name()->c_str() 也就没有验证过（国服 SIG_* 全部未命中，偏移不可信）。
// 真机上按 F7 就是一次崩溃，而它与换肤功能无关，因此整段删除，
// 同时把 F7 键位一起释放，避免留下一个"能按但会崩"的空入口。

// 【2026-12-05 闪退修复】快捷键的实际处理体。
//
// 真机事故：按 PageUp / PageDown / Insert 直接把对局打崩。
// 原因：每个分支都无条件解引用
//     player->get_character_data_stack()->base_skin...
// 而该函数在字段偏移不可用时会返回 nullptr（本轮新增的守卫）；
// 更早的版本则返回野指针。两条路都在窗口过程里踩空，
// 而窗口过程没有异常出口 —— 异常一路传回游戏消息循环，对局直接断。
//
// 规则：
//   · nullptr 一律当作"这一路不可用"，静默跳过，不猜
//   · values 下标必须同时判上下界（原来只判了 >0，空表时取 -1 越界）
static bool handle_hotkey_impl(WPARAM wParam) noexcept
{
	const auto player{ cheatManager.memory->localPlayer };

	// 【2026-12-06 卡顿/闪退修复】
	// 这里原来用 stack->base_skin.model.str 取模型名，走的是未经证实的
	// 结构体布局（真机三次探测都失败）。布局不对时每次按键都在 SEH 内
	// 触发一次访问冲突 —— 异常分发本身就要几十微秒，连按几次就是
	// 肉眼可见的卡顿，最终可能把 ImGui 帧状态搞坏导致闪退。
	//
	// 现在统一走 AIBaseCommon::get_model_str()：它按实测偏移读，读不到
	// 就返回 nullptr，不需要靠异常来兜底。
	const char* playerModel{ player ? player->get_model_str() : nullptr };
	if (!playerModel)
		return true;

	// Ctrl+5：切换形态（gear）。
	if (wParam == 0x35) {
		if (!(::GetAsyncKeyState(VK_LCONTROL) & 0x8000))
			return true;

		const auto stack{ player->get_character_data_stack() };
		if (!stack)
			return true;

		// 【2027-01-02 issue #5】gear 查表用基础英雄哈希：变身期间
		// （模型名是形态名）specialSkins 的 champHash 是基础英雄，
		// 直接按当前模型哈希查会落空。
		SkinDatabase::resolved_skins gearRs{};
		const auto playerHash{ cheatManager.database->resolve_skins(playerModel, gearRs)
			? gearRs.champion_hash
			: fnv::hash_runtime(playerModel) };
		// 【2026-12-06】gear 走实测偏移读，不再直接访问 base_skin.gear。
		const auto curSkin{ stack->get_skin() };
		if (const auto it{ std::ranges::find_if(cheatManager.database->specialSkins,
			[&skin = curSkin, &ph = playerHash](const SkinDatabase::specialSkin& x) noexcept -> bool
			{
				return x.champHash == ph && (x.skinIdStart <= skin && x.skinIdEnd >= skin);
			}) }; it != cheatManager.database->specialSkins.end())
		{
			if (it->gears.empty())
				return true;
			const auto curGear{ stack->get_gear() };
			if (curGear < static_cast<std::int8_t>(it->gears.size()) - 1)
				stack->set_gear(static_cast<std::int8_t>(curGear + 1));
			else
				stack->set_gear(static_cast<std::int8_t>(0));
			stack->update(true);
		}
		return true;
	}

	// 快捷换肤：PageUp / PageDown。
	if (cheatManager.config->quickSkinChange
		&& (wParam == cheatManager.config->nextSkinKey.getKey()
			|| wParam == cheatManager.config->previousSkinKey.getKey()))
	{
		// 【2027-01-02 issue #5】变身期间（模型名是形态名）也用 resolver
		// 回表到基础英雄的皮肤表，快捷键不再静默失效。
		SkinDatabase::resolved_skins rs{};
		if (!cheatManager.database->resolve_skins(playerModel, rs) || !rs.values || rs.values->empty())
			return true;

		const auto& values{ *rs.values };
		const auto count{ static_cast<std::int32_t>(values.size()) };
		const bool next{ wParam == cheatManager.config->nextSkinKey.getKey() };

		if (next) {
			if (++cheatManager.config->current_combo_skin_index > count)
				cheatManager.config->current_combo_skin_index = count;
		} else {
			if (--cheatManager.config->current_combo_skin_index < 0)
				cheatManager.config->current_combo_skin_index = 0;
		}

		const auto idx{ cheatManager.config->current_combo_skin_index };
		if (idx > 0 && idx <= count) {
			r3nz_hb::logv("hotkey: change_skin", "idx", idx);
			player->change_skin(values[idx - 1].model_name, values[idx - 1].skin_id);
		}

		cheatManager.hooks->requestForceApply();
		cheatManager.config->save();
		return true;
	}

	return false;
}

// 【2026-12-06】WM_KEYDOWN 的统一入口：菜单开关 + 热键，全部在 SEH 内。
//
// 为什么菜单开关也要进来：关闭菜单会调 config->save()，它会读玩家的
// model 名（见 Config.cpp 的修复）。即便那里已经判空，也不应该再依赖
// "这条路径一定安全"这种假设 —— 窗口过程一旦漏出异常，游戏的消息循环
// 就被打断，表现就是按一下 Insert 就掉线重连。
//
// 这个函数取代了原来分开的 handle_hotkey_seh / 裸调 save() 两条路：
// 一条入口、一层保护，不会再出现"某条分支忘了包"的情况。
static bool handle_keydown_impl(WPARAM wParam) noexcept
{
	if (wParam == cheatManager.config->menuKey.getKey()) {
		cheatManager.gui->is_open = !cheatManager.gui->is_open;
		if (!cheatManager.gui->is_open)
			cheatManager.config->save();
		return true;
	}
	return handle_hotkey_impl(wParam);
}

static void handle_keydown_seh(WPARAM wParam) noexcept
{
	__try {
		handle_keydown_impl(wParam);
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		// 【2026-12-06】这里必须记录：出现即说明还有未清除的解引用点。
		// 用 logv 而不是 log，让 code 直接可读（0xC0000005 即空指针/越界访问）。
		static int count{ 0 };
		if (++count <= 5) {
			r3nz_hb::logv("keydown SEH caught", "code",
				static_cast<long long>(::GetExceptionCode()));
		}
	}
}

static LRESULT WINAPI wndProc(const HWND window, const UINT msg, const WPARAM wParam, const LPARAM lParam) noexcept
{
	if (ImGui_ImplWin32_WndProcHandler(window, msg, wParam, lParam))
		return true;

	if (msg == WM_KEYDOWN) {
		// 【2026-12-06 闪退修复】菜单开关原来刻意放在 SEH 之外（"不碰游戏内存"），
		// 但关闭菜单时会调 config->save()，而 save() 会读 player 的 model 名。
		// 字段偏移不可用时那是空指针解引用 —— 具体见 Config.cpp 的修复。
		// 为了不再依赖"这条路径很安全"这种假设，整个 WM_KEYDOWN 分支统一保护。
		handle_keydown_seh(wParam);
	}

	return ::CallWindowProc(originalWndProc, window, msg, wParam, lParam);
}

std::once_flag init_device;
std::unique_ptr<::vmt_smart_hook> swap_chain_vmt{ nullptr };

static const ImWchar tahomaRanges[] = {
	0x0020, 0x00FF, // Basic Latin + Latin Supplement
	0x0100, 0x024F, // Latin Extended-A + Latin Extended-B
	0x0250, 0x02FF, // IPA Extensions + Spacing Modifier Letters
	0x0300, 0x03FF, // Combining Diacritical Marks + Greek/Coptic
	0x0400, 0x052F, // Cyrillic + Cyrillic Supplement
	0x0530, 0x06FF, // Armenian + Hebrew + Arabic
	0x0E00, 0x0E7F, // Thai
	0x1E00, 0x1FFF, // Latin Extended Additional + Greek Extended
	0x2000, 0x20CF, // General Punctuation + Superscripts and Subscripts + Currency Symbols
	0x2100, 0x218F, // Letterlike Symbols + Number Forms
	0,
};

namespace d3d_vtable {
	ID3D11Device* d3d11_device{ nullptr };
	ID3D11DeviceContext* d3d11_device_context{ nullptr };
	ID3D11RenderTargetView* main_render_target_view{ nullptr };
	IDXGISwapChain* p_swap_chain{ nullptr };

	// 无捕获转发，供 SEH 包装调用（__try 需要普通函数指针）。
	static void build_menu_thunk() noexcept
	{
		if (cheatManager.gui)
			cheatManager.gui->render();
	}

	// MSVC 不允许 __try 与 C++ 异常处理共存于同一函数（C2713/C2712），
	// 所以分成两层：内层只做 try/catch，外层只做 __try/__except。
	static void build_menu_cxx() noexcept
	{
		try {
			build_menu_thunk();
		} catch (...) {
			static bool once{ false };
			if (!once) { once = true; r3nz_hb::log("GUI menu build: C++ exception suppressed"); }
		}
	}

	// 调用菜单内容构建，并用 SEH + C++ 异常双重隔离。
	//
	// 为什么 SEH 必须在帧边界**之外**调用（而不是放进 GUI::render 内部）：
	//   ImGui::NewFrame 与 EndFrame 必须成对。若在两者之间中断，
	//   ImGui 内部状态机失衡，后续每帧都会失败，表现为整条渲染链静默死掉。
	//   这里保护的是"往当前帧塞控件"这一段，帧本身仍会正常闭合。
	//
	// 【2026-12-05】还必须抓 C++ 异常：GUI::render 是 noexcept，
	// 任何 throw（std::out_of_range / bad_alloc）在里面都会直接 std::terminate。
	// 受控宿主实测"自检窗口已提交"之后无 FIRST DRAW 且无 SEH 记录，
	// 正是走到了这条路径。SEH 抓不到 C++ 异常，反之亦然，两种都要覆盖。
	// 【2026-12-06 可观测性修复】原来只记第一次（once 标志）。
	//
	// 后果：真机上 SEH 每帧都在触发（每帧一次异常分发 = 明显卡顿），
	// 但日志里只有一行，看起来像"偶发一次"。这个假象直接误导了上一轮排查。
	//
	// 现在：前 5 次带序号逐条记录，之后每 600 次再记一次，既能看出
	// "是每帧都在崩"（计数快速上涨）还是"偶发"，又不会把日志写爆。
	static void build_menu_seh() noexcept
	{
		__try {
			build_menu_cxx();
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			static int count{ 0 };
			++count;
			if (count <= 5 || (count % 600) == 0) {
				char detail[96]{};
				wsprintfA(detail, "code=%lld n=%d",
					static_cast<long long>(::GetExceptionCode()), count);
				r3nz_hb::log("GUI menu build SEH caught", detail);
			}
		}
	}

	static void WINAPI create_render_target() noexcept
	{
		ID3D11Texture2D* back_buffer{ nullptr };
		p_swap_chain->GetBuffer(0u, IID_PPV_ARGS(&back_buffer));

		if (back_buffer) {
			d3d11_device->CreateRenderTargetView(back_buffer, nullptr, &main_render_target_view);
			back_buffer->Release();
		}
	}

	static void init_imgui(IDXGISwapChain* device) noexcept
	{
		// 【2026-12-05】这一步在受控 D3D11 宿主上实测会卡住：
		// 日志能走到 "init_device lambda enter"，但从不出现 "init_imgui returned"。
		// 也就是说 Present 挂钩本身是好的（FIRST CALL 已出现），
		// 但初始化没走完 -> 没有 ImGui 上下文 -> 菜单不出现。
		// 下面逐段打点，把"卡在哪一步"变成可观测事实，不再靠推断。
		r3nz_hb::log("init_imgui: enter");

		r3nz_hb::log("init_imgui: loading skin database");
		cheatManager.database->load();
		r3nz_hb::log("init_imgui: skin database loaded");
		cheatManager.logger->addLog("所有皮肤数据已从内存加载!\n");
		ImGui::CreateContext();
		r3nz_hb::log("init_imgui: context created");
		auto& style{ ImGui::GetStyle() };

		// 【2026-12-05】间距与圆角向注入器靠拢。
		// 注入器：外边距 20、按钮圆角 6、内边距舒展。
		// 原来 WindowPadding 6/6、全部 Rounding 0，显得又挤又硬。
		style.WindowPadding = ImVec2(12.0f, 12.0f);
		style.FramePadding = ImVec2(8.0f, 5.0f);
		style.ItemSpacing = ImVec2(8.0f, 6.0f);
		style.ItemInnerSpacing = ImVec2(6.0f, 5.0f);
		style.WindowTitleAlign = ImVec2(0.5f, 0.5f);

		style.ScrollbarSize = 12.0f;

		style.WindowBorderSize = 1.0f;
		style.ChildBorderSize = 1.0f;
		style.PopupBorderSize = 1.0f;
		style.FrameBorderSize = 0;

		style.WindowRounding = 6.0f;
		style.ChildRounding = 4.0f;
		style.FrameRounding = 4.0f;
		style.ScrollbarRounding = 6.0f;
		style.GrabRounding = 4.0f;
		style.TabRounding = 4.0f;
		style.PopupRounding = 4.0f;

		style.AntiAliasedFill = true;
		style.AntiAliasedLines = true;

		const auto colors{ style.Colors };

		// ================================================================
		// 【2026-12-05 统一视觉】ImGui 配色改为与注入器（R3nzSkin.exe）一致。
		//
		// 原样式是琥珀/金色系（Button #835C26、TitleBgActive #E8A321 等），
		// 与注入器的深蓝 + 绿色强调完全是两套视觉，切来切去很割裂。
		//
		// 现在两侧共用同一套色板（数值原取自 tools/injector/injector_gui.cpp 的 theme 命名空间；该文件已于 2026-12-07 随注入架构一起删除，此处数值即唯一来源）：
		//   BG        #0F172A   (15, 23, 42)
		//   CARD      #1B2336   (27, 35, 54)
		//   CARD_EDGE #333F57   (51, 63, 87)
		//   BORDER    #475569   (71, 85, 105)
		//   FG        #F8FAFC   (248, 250, 252)
		//   MUTED     #94A3B8   (148, 163, 184)
		//   ACCENT    #22C55E   (34, 197, 94)
		//   ACCENT_HI #34D36E   (52, 211, 110)
		//   ACCENT_2  #16A34A   (22, 163, 74)
		//   WARN      #F59E0B   (245, 158, 11)
		//   ERROR     #EF4444   (239, 68, 68)
		//
		// ImGui 颜色是 0..1 浮点，这里用 /255 的写法保持与上面十六进制一一对应，
		// 日后改色只需改这一处常量。
		// ================================================================
		const auto rgb = [](int r, int g, int b, float a = 1.0f) {
			return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
		};

		const ImVec4 cBg       { rgb(15, 23, 42) };      // #0F172A
		const ImVec4 cCard     { rgb(27, 35, 54) };      // #1B2336
		const ImVec4 cCardEdge { rgb(51, 63, 87) };      // #333F57
		const ImVec4 cBorder   { rgb(71, 85, 105) };     // #475569
		const ImVec4 cFg       { rgb(248, 250, 252) };   // #F8FAFC
		const ImVec4 cMuted    { rgb(148, 163, 184) };   // #94A3B8
		const ImVec4 cAccent   { rgb(34, 197, 94) };     // #22C55E
		const ImVec4 cAccentHi { rgb(52, 211, 110) };    // #34D36E
		const ImVec4 cAccent2  { rgb(22, 163, 74) };     // #16A34A
		const ImVec4 cWarn     { rgb(245, 158, 11) };    // #F59E0B
		const ImVec4 cError    { rgb(239, 68, 68) };     // #EF4444

		colors[ImGuiCol_Text]                  = cFg;
		colors[ImGuiCol_TextDisabled]          = cMuted;
		colors[ImGuiCol_WindowBg]              = cBg;
		colors[ImGuiCol_ChildBg]               = rgb(0, 0, 0, 0.0f);
		colors[ImGuiCol_PopupBg]               = rgb(27, 35, 54, 0.97f);
		colors[ImGuiCol_Border]                = cCardEdge;
		colors[ImGuiCol_BorderShadow]          = rgb(0, 0, 0, 0.0f);

		// 输入类控件（下拉框 / 输入框）用卡片色，悬停时用强调色的低饱和版本，
		// 激活用强调色 —— 与注入器按钮的三态（normal / hover / pressed）对应。
		colors[ImGuiCol_FrameBg]               = cCard;
		colors[ImGuiCol_FrameBgHovered]        = rgb(52, 211, 110, 0.22f);
		colors[ImGuiCol_FrameBgActive]         = rgb(52, 211, 110, 0.38f);

		// 标题栏：与注入器一致——标题栏是**深色卡片**，绿色只用于按钮等操作元素。
		// 之前把 TitleBgActive 设成纯绿，整条标题变绿，比内容还抢眼，
		// 而且和注入器"深底 + 绿色按钮"的层次正好相反。
		colors[ImGuiCol_TitleBg]               = cCard;
		colors[ImGuiCol_TitleBgActive]         = cCard;
		colors[ImGuiCol_TitleBgCollapsed]      = rgb(27, 35, 54, 0.75f);
		colors[ImGuiCol_MenuBarBg]             = cCard;
		// 标题文字用强调绿，保持品牌色存在感，但只占一行字
		colors[ImGuiCol_Text]                  = cFg;

		colors[ImGuiCol_ScrollbarBg]           = rgb(15, 23, 42, 0.6f);
		colors[ImGuiCol_ScrollbarGrab]         = cBorder;
		colors[ImGuiCol_ScrollbarGrabHovered]  = cMuted;
		colors[ImGuiCol_ScrollbarGrabActive]   = cAccent;

		// 按钮三态：常态用卡片色 + 描边感，悬停/按下才点亮绿色。
		//
		// 【为什么不是常态纯绿】ImGui 的 combo 下拉箭头也走 ImGuiCol_Button
		// （见 imgui_widgets.cpp:690），若 Button 是纯绿，满屏的箭头会变成
		// 一片绿色三角，比内容还抢眼。改成"常态低调、交互时点亮"后：
		//   · 箭头：深色底上的浅色箭头，安静
		//   · 真正的按钮（注入/清理/强制关闭）：悬停即变绿，反馈明确
		// 这也与注入器按钮的行为一致（normal -> hover -> pressed）。
		colors[ImGuiCol_Button]                = rgb(51, 63, 87);       // CARD_EDGE
		colors[ImGuiCol_ButtonHovered]         = cAccentHi;
		colors[ImGuiCol_ButtonActive]          = cAccent2;
		colors[ImGuiCol_CheckMark]             = cAccent;
		colors[ImGuiCol_SliderGrab]            = cAccent;
		colors[ImGuiCol_SliderGrabActive]      = cAccentHi;

		// 列表项 / 下拉选中行：悬停用淡绿，选中用绿
		colors[ImGuiCol_Header]                = rgb(52, 211, 110, 0.25f);
		colors[ImGuiCol_HeaderHovered]         = rgb(52, 211, 110, 0.45f);
		colors[ImGuiCol_HeaderActive]          = cAccent;

		colors[ImGuiCol_Separator]             = cCardEdge;
		colors[ImGuiCol_SeparatorHovered]      = cAccent;
		colors[ImGuiCol_SeparatorActive]       = cAccentHi;

		colors[ImGuiCol_ResizeGrip]            = cCardEdge;
		colors[ImGuiCol_ResizeGripHovered]     = cAccent;
		colors[ImGuiCol_ResizeGripActive]      = cAccentHi;

		// 标签页：未选中低调，选中与悬停走强调色
		colors[ImGuiCol_Tab]                   = cCard;
		colors[ImGuiCol_TabHovered]            = cAccentHi;
		colors[ImGuiCol_TabActive]             = cAccent;
		colors[ImGuiCol_TabUnfocused]          = rgb(27, 35, 54, 0.85f);
		colors[ImGuiCol_TabUnfocusedActive]    = rgb(22, 163, 74, 0.75f);

		colors[ImGuiCol_PlotLines]             = cMuted;
		colors[ImGuiCol_PlotLinesHovered]      = cWarn;
		colors[ImGuiCol_PlotHistogram]         = cAccent;
		colors[ImGuiCol_PlotHistogramHovered]  = cAccentHi;
		colors[ImGuiCol_TextSelectedBg]        = rgb(52, 211, 110, 0.35f);
		colors[ImGuiCol_DragDropTarget]        = cWarn;
		colors[ImGuiCol_NavHighlight]          = cAccent;
		colors[ImGuiCol_NavWindowingHighlight] = rgb(248, 250, 252, 0.70f);
		colors[ImGuiCol_NavWindowingDimBg]     = rgb(15, 23, 42, 0.55f);
		colors[ImGuiCol_ModalWindowDimBg]      = rgb(15, 23, 42, 0.65f);

		auto& io{ ImGui::GetIO() }; (void)io;
		io.IniFilename = nullptr;
		io.LogFilename = nullptr;
		io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;

		if (PWSTR pathToFonts; SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_Fonts, 0, nullptr, &pathToFonts))) {
			const std::filesystem::path path{ pathToFonts };
			::CoTaskMemFree(pathToFonts);

			// C3: 逐个字体判返回值。任一缺失不能影响其余，也不能让 io.Fonts 为空。
			// 国服环境可能没有 malgun.ttf（韩文），缺了会让整个 UI 字体链崩掉。
			ImFontConfig cfg;
			cfg.SizePixels = 15.0f;
			bool anyLoaded{ false };

			if (io.Fonts->AddFontFromFileTTF((path / "tahoma.ttf").string().c_str(), cfg.SizePixels, &cfg, tahomaRanges)) {
				anyLoaded = true;

				cfg.MergeMode = true;
				io.Fonts->AddFontFromFileTTF((path / "malgun.ttf").string().c_str(), cfg.SizePixels, &cfg, io.Fonts->GetGlyphRangesKorean());

				// 【2026-12-04】界面上所有文字已改为中文，这里需要一个含汉字与中文标点的字形范围。
				//
				// 原来用 GetGlyphRangesChineseFull()，那是 **21,761 个字形** ——
				// 15px 下字体纹理要 4096x4096（RGBA32 约 16 MB），且开局时要把两万多个
				// 字形逐个光栅化，在游戏进程里是明显的一次性卡顿。
				//
				// 改为「常用简体 2500 字」为底，再用 ImFontGlyphRangesBuilder 把
				// 界面上真实出现的字补进去。这样：
				//   · 纹理约 1024x1024（约 1 MB），比原来小 94%；
				//   · 不会出现"改了文案就冒出方块字"的问题 —— 新增的字自动包含。
				//
				// 注意 uiChars 必须包含本文件与 GUI.cpp 里所有会显示的中文字符串，
				// 漏字会渲染成方块。加新文案后如果看到方块，把它补进下面的字面量即可。
				{
					static const char uiChars[]{
						"构建时间默认本人皮肤设置当前只做一次形态饰品其他英雄敌方友全局小兵蓝色防御塔红野"
						"怪日志它菜单按键名显示玩家彩虹文字快捷换勾选后，无需打开用下面的即可切。上个除外"
						"部恢复把所有（）为随机更体缩放调整大强制关闭会返回重连界帧率自动滚项清空筛线程已"
						"隐藏未能及找到工作退出偏移解析读不内存特征码报告写配加载初始化完成挂钩功掉游戏仍"
						"驻留在器锁里活模型归属者是否史诗数据从改了案就冒块都没目录原函新渲染链于启旧版禁"
						"继续运行对象量变手请求要进给己和队发性由式驱减少入客户端；卡死扫描基址必填缺失什"
						"么说明主组条现场命中哪效、多最那"
						// 【2026-12-07】页脚新增文案用字。页脚文字不在皮肤表里，
						// 自动收集覆盖不到，必须在这里显式补上，否则渲染成方块。
						"国服适配版基于上游署名"
					};

					ImFontGlyphRangesBuilder builder;
					builder.AddRanges(io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
					builder.AddText(uiChars);

					// ==========================================================
					// 【2026-12-06 乱码修复】把皮肤表里所有会显示的字补进字形集
					//
					// 事故：真机上「黑帮狂花 金克丝」显示成「？？狂花 金克丝」。
					// 皮肤名来自 Data Dragon 9287 条，其中大量用字不在
					// 「常用简体 2500 字」里（「帮」就不在），缺字形就渲染成「？」。
					//
					// 手写补字补不全 —— 9287 条名字 + 173 个英雄名，靠人肉列举必然漏。
					// 现在从已经加载好的皮肤表里自动收集每个码点。
					//
					// 时序：init_imgui() 在 274 行已经调过 database->load()，
					// 所以这里 champions_skins 已填充完毕（真机日志证实：
					// load_generated_table entries n=9287 出现在字体初始化之前）。
					// ==========================================================
					if (cheatManager.database) {
						cheatManager.database->collect_display_glyphs(
							[&builder](unsigned int cp) noexcept {
								// ImWchar 在 ImGui 默认配置下是 16 位：
								// 基本多文种平面之外的码点无法表示，直接跳过，
								// 否则会被截断成错误的字（比缺字更糟）。
								if (cp <= 0xFFFFu)
									builder.AddChar(static_cast<ImWchar>(cp));
							});
					}

					static ImVector<ImWchar> ranges;
					builder.BuildRanges(&ranges);

					io.Fonts->AddFontFromFileTTF((path / "msyh.ttc").string().c_str(), cfg.SizePixels, &cfg, ranges.Data);
				}
				cfg.MergeMode = false;
			}

			if (!anyLoaded) {
				// 兜底：至少保证有可渲染字体，否则 ImGui 后续会断言/崩溃
				io.Fonts->AddFontDefault();
				cheatManager.logger->addLog("字体: 一个都没加载成功，改用默认字体\n");
			} else {
				cheatManager.logger->addLog("字体已加载!\n");
			}
		} else {
			// 连字体目录都拿不到，同样兜底
			io.Fonts->AddFontDefault();
			cheatManager.logger->addLog("字体: 字体目录不可用，改用默认字体\n");
		}

		// 【2026-12-05】窗口句柄兜底。
		// 正常路径由 memory->update() 从 SIG_G_WINDOW 解析出的全局变量取，
		// 但若那条码失效（window 为空），ImGui_ImplWin32_Init(nullptr) 会失败，
		// 菜单同样出不来。这里用"本进程主窗口"兜底，不依赖任何特征码。
		if (!cheatManager.memory->window) {
			struct Ctx { DWORD pid; HWND best; DWORD bestArea; } ctx{ ::GetCurrentProcessId(), nullptr, 0 };

			::EnumWindows([](HWND h, LPARAM lp) -> BOOL {
				auto* c{ reinterpret_cast<Ctx*>(lp) };
				DWORD pid{ 0 };
				::GetWindowThreadProcessId(h, &pid);
				if (pid != c->pid) return TRUE;
				if (!::IsWindowVisible(h)) return TRUE;

				RECT r{};
				if (!::GetClientRect(h, &r)) return TRUE;
				const DWORD area{ static_cast<DWORD>((r.right - r.left) * (r.bottom - r.top)) };
				if (area > c->bestArea) {
					c->bestArea = area;
					c->best = h;
				}
				return TRUE;
			}, reinterpret_cast<LPARAM>(&ctx));

			if (ctx.best) {
				cheatManager.memory->window = ctx.best;
				cheatManager.logger->addLog(
					"窗口句柄由 EnumWindows 兜底获得（SIG_G_WINDOW 未命中时）。\n");
			}
		}

		r3nz_hb::log("init_imgui: resolving window");
		ImGui_ImplWin32_Init(cheatManager.memory->window);
		r3nz_hb::log("init_imgui: win32 backend init done");

		p_swap_chain = device;
		p_swap_chain->GetDevice(__uuidof(d3d11_device), reinterpret_cast<void**>(&(d3d11_device)));
		r3nz_hb::log("init_imgui: got D3D11 device");
		if (!d3d11_device) {
			// 交换链拿不到设备就无法渲染，直接返回，避免后面空指针解引用。
			r3nz_hb::log("init_imgui ABORT: GetDevice returned null");
			return;
		}
		d3d11_device->GetImmediateContext(&d3d11_device_context);
		r3nz_hb::log("init_imgui: got immediate context");
		create_render_target();
		r3nz_hb::log("init_imgui: render target created");
		::ImGui_ImplDX11_Init(d3d11_device, d3d11_device_context);
		r3nz_hb::log("init_imgui: dx11 backend init done");
		::ImGui_ImplDX11_CreateDeviceObjects();
		r3nz_hb::log("init_imgui: dx11 device objects created");

		// window 为空时这里会把 GWLP_WNDPROC 设到 null，后续按键收不到。
		// 已在上面用 EnumWindows 兜底过；若仍为空则跳过，保住菜单渲染链。
		if (cheatManager.memory->window) {
			originalWndProc = WNDPROC(::SetWindowLongPtr(cheatManager.memory->window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&wndProc)));
			cheatManager.logger->addLog("WndProc 已挂钩!\n\t原函数: 0x%X\n\t新函数: 0x%X\n", &originalWndProc, &wndProc);
			r3nz_hb::log("init_imgui: wndproc hooked");
		} else {
			r3nz_hb::log("init_imgui: WARN window is null, wndproc NOT hooked (Insert will not toggle)");
		}

		r3nz_hb::log("init_imgui: exit");
	}

	// ===================================================================
	// 【2026-12-07 新增】死亡重生后皮肤重置的自愈看护
	//
	// 现象（真机）：选中皮肤 13，死亡重生后外观回到默认皮肤，而菜单仍认为
	// 当前是 13；此时按 PageDown 会切到 14 —— 说明 GUI 侧状态没漂移，
	// 漂的是游戏侧的外观数据。
	//
	// 两层修法：
	//   1. AIBaseCommon::change_skin() 现在同时写 stack(vector) 首元素的
	//      skin —— 从源头让游戏重建外观时拿到我们的值（见该函数注释）。
	//   2. 本函数是兜底层：只要 base_skin 或 stack 首元素的 skin 与菜单里
	//      记录的目标不一致，就重新下发一次。游戏若走别的路径把外观重置，
	//      这里能把状态拉回来。
	//
	// 安全边界（每一条都是为了"不产生新问题"）：
	//   · 只在用户确实选了皮肤（current_combo_skin_index > 0）时工作 ——
	//     选了"默认"就不该有任何写入，否则用户回不到原皮。
	//   · 偏移 / 玩家 / 模型名任一读不到就直接返回，不猜。
	//   · 【2026-12-21 issue #3 / 2027-01-02 issue #6】漂移先快速下发、
	//     再确认重建：原来"连续 2 次采样（≈100 ms）就立刻调 update(true)"
	//     会撞上游戏自己的重生重建，把模型留在半成品（透明）；于是改成了
	//     固定等 1.5s —— 但代价是每次复活皮肤都要 1.5~2s 才回来（用户
	//     本轮反馈）。现在改成两段式：漂移持续 250ms 就下发（常见情况
	//     ~0.3s 回皮），下发 1.2s 后无条件 force 重建一次兜底 —— 早期
	//     下发若真撞上了重建，字段值此时已正确、只有跳过幂等短路的
	//     force 路径能把半成品模型修复，最坏 ~1.2s 内被确认步纠正。
	//   · 同一目标最多每 500 ms 自愈一次；连续自愈超过 4 次说明"写完立刻
	//     又被重置"，此时退避 10 秒并留一条日志，避免变成每 500 ms 一次的
	//     写入抖动。
	//   · Viego / Sylas 跳过：他们变身时 stack 里会多出别的英雄的条目，
	//     按模型名查表会把别人的皮肤套到自己身上（与 init() 里 stack 同步
	//     段同一条例外）。
	//
	// 【2027-01-02 issue #5】本看护已拆成两段并升级：
	//   · 玩家段（reapply_player_if_drifted）：查表改走 resolve_skins()，
	//     变身英雄开大后按形态模型名回表，变身期间不再失效；
	//   · 队友/敌人段（heal_others_if_drifted）：配置过皮肤的其他英雄
	//     重生后皮肤不再丢失（他们的重生不改变 heroList 长度，
	//     原实现永远不会再下发）。
	// ===================================================================
// ===================================================================
// 【2027-01-02 issue #5】看护参数与逐对象状态槽（玩家 + 队友/敌人共用）。
// 【2027-01-02 issue #6】1500ms 落定 -> 250ms + 确认重建步。
// 【2027-01-02 issue #8】**即时下发**：检测到漂移当帧就写（50ms 门控内
//   必然发生），不再有落定窗口 —— 用户要求复活/变身后皮肤无延迟。
//   早期下发撞上游戏自己的重建（旧 issue #3 透明场景）由确认步兜底：
//     · 确认步：下发后 kConfirmDelayMs(1200ms) 无条件 force_rebuild
//       重建一次。若首写被游戏的重建覆盖/留在半成品状态，此时字段值
//       已正确、正常路径会被幂等短路挡住，只有 force 路径能重建干净
//       —— 最坏情况"最多 ~1.2s 后被确认步修正"。
//   时序约束：同一目标两次写入最少隔 kHealIntervalMs(500ms)；连续
//   自愈超过 kMaxHealRun 次退避 10s（游戏持续重置时写入只会火上浇油）。
// ===================================================================
namespace reapply {

	constexpr ::DWORD kConfirmDelayMs{ 1200 };   // 下发后多久做一次确认重建
	constexpr ::DWORD kHealIntervalMs{ 500 };     // 两次下发之间的最小间隔
	constexpr ::DWORD kHealBackoffMs{ 10000 };    // 连续自愈失败后的退避
	constexpr std::int32_t kMaxHealRun{ 4 };

	// 队友/敌人看护的逐对象状态槽。heroList 里的对象指针一局内稳定，
	// 16 个槽远超"配置过皮肤的其他英雄"数量；槽满时按轮转覆盖。
	struct other_heal_state {
		const void* obj{ nullptr };
		::DWORD confirmAt{ 0 };
		std::int32_t run{ 0 };
	};
	constexpr std::size_t kMaxOtherHealSlots{ 16 };

	// 通用漂移自愈：base_skin 与 stack 首元素任一与目标皮肤不符即下发
	//（issue #8：检测当帧就写，无落定窗口）。
	//
	// 【2027-01-02 issue #6】确认步挂在 confirmAt 上，**先于** drifted
	// 判断执行 —— 确认时刻到达时字段多半已正确（drift==false），但恰恰
	// 这种"无漂移"场景才需要 force 重建去修复早期下发留下的半成品外观。
	bool heal_if_drifted(AIBaseCommon* obj, const char* model, std::int32_t targetSkin,
		::DWORD now, const char* tag,
		::DWORD& confirmAt, ::DWORD& lastApply, ::DWORD& backoffUntil,
		std::int32_t& healRun, std::int32_t& healTotal) noexcept
	{
		const auto stack{ obj->get_character_data_stack() };
		if (!stack)
			return false;

		// ---- 确认步（issue #6）：到点就无条件重建一次 ----
		// 退避期间不发确认（那时说明游戏在持续重置，写入只会火上浇油）；
		// 与普通下发共用 lastApply 节拍，避免确认步紧跟一次新的下发。
		if (confirmAt != 0
			&& static_cast<std::int32_t>(now - confirmAt) >= 0
			&& (backoffUntil == 0 || static_cast<std::int32_t>(now - backoffUntil) >= 0)
			&& (lastApply == 0 || (now - lastApply) >= kHealIntervalMs))
		{
			confirmAt = 0;
			lastApply = now;
			++healTotal;

			char detail[128]{};
			wsprintfA(detail, "%s want=%ld n=%ld", tag,
				static_cast<long>(targetSkin), static_cast<long>(healTotal));
			r3nz_hb::log("reapply: confirm rebuild", detail);

			obj->change_skin(model, targetSkin, true);
			return true;
		}

		const auto baseSkin{ stack->get_skin() };
		const auto frontSkin{ stack->get_front_skin() };
		const bool drifted{ (baseSkin >= 0 && baseSkin != targetSkin)
			|| (frontSkin >= 0 && frontSkin != targetSkin) };

		if (!drifted) {
			// 目标状态稳定：清空计数。
			healRun = 0;
			return false;
		}

		if (backoffUntil != 0 && static_cast<std::int32_t>(now - backoffUntil) < 0)
			return false;

		if (lastApply != 0 && (now - lastApply) < kHealIntervalMs)
			return false;

		lastApply = now;
		++healRun;
		++healTotal;

		if (healRun > kMaxHealRun) {
			backoffUntil = now + kHealBackoffMs;
			healRun = 0;
			confirmAt = 0;
			static bool once{ false };
			if (!once) {
				once = true;
				r3nz_hb::log("reapply: backing off 10s (drift keeps coming back)");
			}
			return false;
		}

		// 这条日志是"重置到底发生在哪一层"的证据：base=base_skin，
		// front=stack 首元素。tag 区分自己（self）与队友/敌人（other）。
		char detail[144]{};
		wsprintfA(detail, "%s base=%ld front=%ld want=%ld n=%ld",
			tag,
			static_cast<long>(baseSkin), static_cast<long>(frontSkin),
			static_cast<long>(targetSkin), static_cast<long>(healTotal));
		r3nz_hb::log("reapply: drift healed", detail);

		obj->change_skin(model, targetSkin);
		// 挂一次确认：kConfirmDelayMs 后无条件 force 重建（issue #6）。
		// 若期间又发生新的漂移自愈，confirmAt 会被顺延，始终只有一次待确认。
		confirmAt = now + kConfirmDelayMs;
		return true;
	}
}

// 玩家自己的漂移看护。
//
// 【2027-01-02 issue #5】查表改走 SkinDatabase::resolve_skins()：
// 豹女/蜘蛛/龙女/纳尔/凯隐开大后模型名变成形态名（NidaleeCougar 等），
// 直接 champions_skins[modelHash] 落空，原来的实现会在 values.empty()
// 处提前返回 —— 变身期间整段自愈失效，模型保持自己的皮肤（issue 报告 1）。
// resolve_skins 按最长前缀回表返回基础英雄的皮肤表，变身期间也能取到
// 目标皮肤；下发用当前（形态）模型名，update(true) 会按栈顶记录重建。
static void reapply_player_if_drifted(AIBaseCommon* player, ::DWORD now) noexcept
{
	const auto idxCfg{ cheatManager.config->current_combo_skin_index };
	if (idxCfg <= 0)
		return;

	const auto model{ player->get_model_str() };
	if (!model || !model[0])
		return;

	const auto modelHash{ fnv::hash_runtime(model) };
	if (modelHash == FNV("Viego") || modelHash == FNV("Sylas"))
		return;

	SkinDatabase::resolved_skins rs{};
	if (!cheatManager.database->resolve_skins(model, rs) || !rs.values || rs.values->empty())
		return;

	const auto idx{ idxCfg - 1 };
	if (idx < 0 || static_cast<std::size_t>(idx) >= rs.values->size())
		return;

	const auto targetSkin{ (*rs.values)[idx].skin_id };

	static bool armed{ false };
	if (!armed) {
		armed = true;
		r3nz_hb::logv("reapply: watch armed", "idx", idxCfg);
	}

	static ::DWORD lastApply{ 0 };
	static ::DWORD backoffUntil{ 0 };
	static ::DWORD confirmAt{ 0 };
	static std::int32_t healRun{ 0 };
	static std::int32_t healTotal{ 0 };

	reapply::heal_if_drifted(player, model, targetSkin, now, "self",
		confirmAt, lastApply, backoffUntil, healRun, healTotal);
}

// ===================================================================
// 【2027-01-02 issue #5】队友/敌人（配置过皮肤的）漂移看护。
//
// 这是"等等"类反馈里同样存在的缺口：队友/敌人的皮肤只在 heroList
// 数量变化或 forceApply 时下发一次，而英雄死亡重生不改变列表长度 ——
// 他们一重生，游戏按服务端皮肤重建外观，我们选的皮肤就永久丢失
// （直到下一次有人进对局）。现在与玩家看护同一套时序（即时下发 +
// 1.2s 确认重建 + 500ms 限频 + 连续失败退避，见 issue #6/#8）持续兜住。
//
// 安全边界：
//   · 只处理配置过皮肤（config entry > 0）的英雄，没配置的一个字节都不写；
//   · PracticeTool_TargetDummy / Viego / Sylas 跳过（理由同 init()）；
//   · 每个对象独立判漂移与落定，写路径复用 change_skin（内部幂等短路，
//     没漂移时零写入）。
// ===================================================================
static void heal_others_if_drifted(AIBaseCommon* player, ::DWORD now) noexcept
{
	const auto heroes{ cheatManager.memory->heroList };
	if (!verify_hero_list(heroes, cheatManager.memory->base))
		return;
	if (!is_readable_pointer(player, 0x40))
		return;

	static ::DWORD lastApply{ 0 };
	static ::DWORD backoffUntil{ 0 };
	static std::int32_t healTotal{ 0 };

	// 全局限频：所有其他英雄共用一个下发节奏。
	if (lastApply != 0 && (now - lastApply) < reapply::kHealIntervalMs)
		return;
	if (backoffUntil != 0 && static_cast<std::int32_t>(now - backoffUntil) < 0)
		return;

	const auto myTeam{ player->get_team() };

	static reapply::other_heal_state slots[reapply::kMaxOtherHealSlots];
	static std::size_t cursor{ 0 };

	for (std::int32_t i{ 0 }; i < heroes->length; ++i) {
		const auto hero{ heroes->list[i] };
		if (!hero || hero == player)
			continue;
		if (!is_readable_pointer(hero, 0x40))
			continue;

		const auto model{ hero->get_model_str() };
		if (!model || !model[0])
			continue;

		const auto modelHash{ fnv::hash_runtime(model) };
		if (modelHash == FNV("PracticeTool_TargetDummy")
			|| modelHash == FNV("Viego") || modelHash == FNV("Sylas"))
			continue;

		// 变身期间模型名是形态名，resolve_skins 给出基础英雄的哈希，
		// 配置键保持与 init() 下发时一致。
		SkinDatabase::resolved_skins rs{};
		if (!cheatManager.database->resolve_skins(model, rs) || !rs.values || rs.values->empty())
			continue;

		const auto& cfgMap{ myTeam != hero->get_team()
			? cheatManager.config->current_combo_enemy_skin_index
			: cheatManager.config->current_combo_ally_skin_index };
		const auto entry{ cfgMap.find(rs.champion_hash) };
		if (entry == cfgMap.end() || entry->second <= 0)
			continue;
		const auto idx{ entry->second - 1 };
		if (idx < 0 || static_cast<std::size_t>(idx) >= rs.values->size())
			continue;
		const auto targetSkin{ (*rs.values)[idx].skin_id };

		reapply::other_heal_state* slot{ nullptr };
		for (auto& s : slots) {
			if (s.obj == hero) { slot = &s; break; }
		}
		if (!slot) {
			slot = &slots[cursor];
			cursor = (cursor + 1) % reapply::kMaxOtherHealSlots;
			*slot = {};
			slot->obj = hero;
		}

		reapply::heal_if_drifted(hero, model, targetSkin, now, "other",
			slot->confirmAt, lastApply, backoffUntil, slot->run, healTotal);
	}
}

// ===================================================================
// 【2027-01-02 issue #8】玩家自己的克隆体/幻象看护。
//
// 用户反馈：劫影子放的技能特效已是所选皮肤，但**影子本体**仍是原皮
// —— 影子不是英雄（不在 heroList），而是 minionList 里的一个对象
//（AIMinionClient : AIBaseCommon），有自己的 CharacterDataStack，
// 出生时皮肤取默认值；玩家段与"队友/敌人"段两路看护都覆盖不到它。
// 同类对象：萨科镜像、悟空分身、乐芙兰镜像等"本体同模型"的克隆。
//
// 策略（从严收窄，宁漏勿错）：
//   · 只扫 minionList，每 kCloneScanIntervalMs(250ms) 一次
//    （列表可达数百项，模型名哈希有成本）；
//   · 只处理**模型名与玩家基础英雄模型名完全相同**（strcmp==0）的
//     对象 —— 排除小兵/野怪/装备型宠物（AnnieTibbers、NidaleeTrap
//     等都带后缀，不会精确命中）；
//   · 只处理**与玩家同队**的对象 —— 敌方镜像英雄的克隆属于对手，
//     不碰；
//   · 目标皮肤直接沿用玩家当前所选（玩家段已把 idxCfg/resolve_skins
//     验过一遍）；下发走 change_skin，幂等短路保证无漂移零写入；
//   · Viego / Sylas 玩家跳过（与玩家段同一条例外）。
//
// 诊断：对"前缀匹配但不精确匹配"的模型名，一局限量记录一次
//（至多 8 个不同名字）—— 若真机影子模型名带后缀（如 ZedShadow），
// 这条日志就是下一轮扩展 whitelist 的直接证据。
// ===================================================================
static void heal_own_clones_if_drifted(AIBaseCommon* player, ::DWORD now) noexcept
{
	constexpr ::DWORD kCloneScanIntervalMs{ 250 };

	const auto idxCfg{ cheatManager.config->current_combo_skin_index };
	if (idxCfg <= 0)
		return;

	const auto playerModel{ player->get_model_str() };
	if (!playerModel || !playerModel[0])
		return;

	const auto playerHash{ fnv::hash_runtime(playerModel) };
	if (playerHash == FNV("Viego") || playerHash == FNV("Sylas"))
		return;

	// 基础英雄模型名 = 皮肤表里 skin_id==0 条目的 model_name。
	SkinDatabase::resolved_skins rs{};
	if (!cheatManager.database->resolve_skins(playerModel, rs)
		|| !rs.values || rs.values->empty())
		return;
	const char* baseModel{ nullptr };
	for (const auto& si : *rs.values) {
		if (si.skin_id == 0) { baseModel = si.model_name; break; }
	}
	if (!baseModel || !baseModel[0])
		return;

	const auto idx{ idxCfg - 1 };
	if (idx < 0 || static_cast<std::size_t>(idx) >= rs.values->size())
		return;
	const auto targetSkin{ (*rs.values)[idx].skin_id };

	const auto minions{ cheatManager.memory->minionList };
	if (!minions || !is_readable_pointer(minions, 0x18))
		return;

	static ::DWORD lastScan{ 0 };
	if (lastScan != 0 && (now - lastScan) < kCloneScanIntervalMs)
		return;
	lastScan = now;

	__try {
		const auto len{ minions->length };
		if (len <= 0 || len > 4096)
			return;
		if (!minions->list)
			return;

		const auto myTeam{ player->get_team() };
		const auto baseLen{ std::strlen(baseModel) };

		for (std::int32_t i{ 0 }; i < len; ++i) {
			const auto obj{ minions->list[i] };
			if (!obj || obj == player)
				continue;
			if (!is_readable_pointer(obj, 0x40))
				continue;

			const auto objModel{ obj->get_model_str() };
			if (!objModel || !objModel[0])
				continue;

			// 精确匹配才写；前缀匹配只做一次性诊断日志。
			if (std::strcmp(objModel, baseModel) == 0) {
				if (obj->get_team() != myTeam)
					continue;
				// 玩家段同款节拍：lastApply 已是玩家/队友敌人共用的，
				// 这里独立一个节拍，避免克隆体下发挤占主节拍。
				static ::DWORD lastCloneApply{ 0 };
				static ::DWORD cloneBackoffUntil{ 0 };
				static ::DWORD cloneConfirmAt{ 0 };
				static std::int32_t cloneRun{ 0 };
				static std::int32_t cloneTotal{ 0 };

				if (cloneBackoffUntil != 0
					&& static_cast<std::int32_t>(now - cloneBackoffUntil) < 0)
					continue;
				if (lastCloneApply != 0 && (now - lastCloneApply) < reapply::kHealIntervalMs)
					continue;

				reapply::heal_if_drifted(obj, objModel, targetSkin, now, "clone",
					cloneConfirmAt, lastCloneApply, cloneBackoffUntil,
					cloneRun, cloneTotal);
			} else if (std::strncmp(objModel, baseModel, baseLen) == 0) {
				// 带后缀的候选（如 ZedShadow?）：一局每名字只记一次。
				static fnv::hash seen[8]{ 0, 0, 0, 0, 0, 0, 0, 0 };
				const auto h{ fnv::hash_runtime(objModel) };
				bool logged{ false };
				for (const auto s : seen) {
					if (s == h) { logged = true; break; }
				}
				if (!logged) {
					for (auto& s : seen) {
						if (s == 0) { s = h; break; }
					}
					char detail[128]{};
					wsprintfA(detail, "model=%s (prefix of %s, not exact -- skipped)", objModel, baseModel);
					r3nz_hb::log("clone scan: candidate", detail);
				}
			}
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		// minionList 指针可能来自形状兜底，坏了就整轮跳过。
	}
}

static void reapply_if_drifted() noexcept
{
	const auto player{ cheatManager.memory->localPlayer };
	if (!player || !AIBaseCommon::stack_offset_usable())
		return;

	// 50 ms 门控（2026-12-10 卡顿修复保留）：144 fps 下 Present 每秒进
	// 144 次，没必要每次都读内存；玩家与队友/敌人两组看护共用这一次节拍。
	static ::DWORD lastCheck{ 0 };
	const auto now{ ::GetTickCount() };
	if (lastCheck != 0 && (now - lastCheck) < 50u)
		return;
	lastCheck = now;

	reapply_player_if_drifted(player, now);
	heal_others_if_drifted(player, now);
	heal_own_clones_if_drifted(player, now);
}

	static void render() noexcept
	{
		// ================================================================
		// 【2026-12-10】帧间隔统计（每 10 秒一条日志）。
		//
		// 为什么需要：卡顿有两个完全不同的来源，处理方式也完全不同 ——
		//   (a) 我们自己的 render() 太重
		//   (b) render() 很快，但游戏管线本身慢（GPU、垂直同步、资源加载）
		// 只看"掉帧"这一个现象无法区分，之前几轮都在猜。
		//
		// 这里用 QPC 量相邻两帧的间隔，每 10 秒输出：帧数、平均帧间隔、最差帧。
		//   avg ≈ 16ms  -> 60 fps，正常
		//   avg ≈ 33ms  -> 30 fps
		//   avg ≈ 580ms -> 1.7 fps（本轮修复前的实测值）
		// 成本是两次 QueryPerformanceCounter，可忽略。
		// ================================================================
		{
			static ::LARGE_INTEGER freq{};
			static ::LARGE_INTEGER prev{};
			static ::LARGE_INTEGER reportAt{};
			static double sumMs{ 0.0 };
			static double worstMs{ 0.0 };
			static std::uint32_t frames{ 0 };

			::LARGE_INTEGER now{};
			::QueryPerformanceCounter(&now);
			if (freq.QuadPart == 0) {
				::QueryPerformanceFrequency(&freq);
				prev = now;
				reportAt = now;
			}

			const double gapMs{ static_cast<double>(now.QuadPart - prev.QuadPart) * 1000.0
				/ static_cast<double>(freq.QuadPart == 0 ? 1 : freq.QuadPart) };
			prev = now;

			// 超过 5 秒的间隔是"切出窗口 / 加载中"，不计入统计，否则均值被拉爆
			if (gapMs > 0.0 && gapMs < 5000.0) {
				sumMs += gapMs;
				++frames;
				if (gapMs > worstMs) worstMs = gapMs;
			}

			if (freq.QuadPart != 0
				&& now.QuadPart - reportAt.QuadPart > freq.QuadPart * 10) {
				if (frames > 0) {
					const double avgMs{ sumMs / static_cast<double>(frames) };
					r3nz_hb::logv("perf: frames per 10s", "n", static_cast<long long>(frames));
					r3nz_hb::logv("perf: avg frame ms x10", "v", static_cast<long long>(avgMs * 10.0));
					r3nz_hb::logv("perf: worst frame ms x10", "v", static_cast<long long>(worstMs * 10.0));
				}
				sumMs = 0.0;
				worstMs = 0.0;
				frames = 0;
				reportAt = now;
			}
		}

		// 静态快照辅助：把"菜单能不能画"的三个必要条件变成一行可读证据。
		const auto rtv_state = []() -> const char* {
			if (!main_render_target_view)      return "render: rtv NULL (create_render_target failed)";
			if (!d3d11_device_context)         return "render: context NULL";
			if (!cheatManager.gui->is_open)    return "render: is_open false (press the menu key)";
			return "render: all conditions met";
		};

		// ================================================================
		// 【2026-12-05 第二轮关键修复】"是否在对局中"必须用**实际存在的对象**判断
		//
		// 第一轮修复把渲染菜单从 `client && Running` 里解耦出来了，菜单能画了。
		// 但换肤下发那一段（本函数第一层）仍然写作：
		//     const auto client{ cheatManager.memory->client };
		//     const bool inMatch{ client && client->game_state == Running };
		//
		// 而国服的 SIG_GAMECLIENT 从未命中（外服码在国服指令已变），
		// 于是 client 恒为 nullptr，inMatch 恒为 false，
		// **换肤下发一次都不会执行** —— 这正是"菜单能出来但皮肤不变"的直接原因。
		//
		// 关键事实：GameClient 只被用来读 game_state 这一个字段，
		// 它**从未参与换肤本身**。真正的换肤数据全部来自：
		//     localPlayer  (SIG_PLAYER)            已 resolved
		//     heroList     (SIG_HEROlIST)          已 resolved
		//     minionList   (SIG_MINIONLIST)        已 resolved
		//     CharacterDataStack / Push / Update   已 resolved
		// 这些在国服都能解析（见交接文档 §3.5 真机报告）。
		//
		// 所以判据改成"拿得到玩家对象且英雄列表非空"，完全不依赖 GameClient。
		// GameClient 若将来补上，仍作为额外的一致性信号，但不再是必要条件。
		// ================================================================
		const auto client{ cheatManager.memory->client };
		const auto player{ cheatManager.memory->localPlayer };
		const auto heroes{ cheatManager.memory->heroList };

		// 玩家对象存在 + 英雄列表有内容 => 已经在对局里。
		//
		// 【2026-12-05 第三次修正】国服的 SIG_HEROLIST / SIG_PLAYER 也未必命中，
		// 若把"英雄列表非空"当硬条件，换肤在特征码补齐前永远进不去。
		// 所以改成**多级降级**，任何一级成立就允许下发：
		//   L1: player 有效 且 heroList 有内容      —— 最理想，可给敌方/友方换肤
		//   L2: player 有效（heroList 缺失）        —— 仍能给自己换肤（主要目标）
		//   L3: 以上都不成立                        —— 不下发，只画菜单
		// 判据只用"指针是否可读"，绝不解引用可疑地址。
		const bool listReady{ heroes && heroes->length > 0 && heroes->list };

		// ================================================================
		// 【2026-12-07 根因修复】playerOk 原来写的是
		//     player > memory->base
		// 这条判据假设"对局对象一定分配在模块镜像之上"。真机实测不成立：
		//
		//     player = 0x94E02010
		//     base   = 0x140000000     （模块基址）
		//     player < base            ->  playerOk 恒为 false
		//
		// 于是 inMatch 恒为 false，`if (inMatch)` 整段不执行，
		// **Hooks::init() 一次都不会被调用**。而小兵/防御塔/野怪三类换肤
		// 全部写在 init() 里 —— 这就是"英雄能换、小兵/塔/野怪不能换"的原因。
		// 英雄走的是 GUI 的 change_skin 直连路径，绕过了 init()。
		//
		// 证据：pid=15052 那局日志里 `render: list probe ok=1` 有（该段在
		// if (inMatch) 之外），但 `Hooks::init` 的任何一行都没有。
		//
		// 正确判据不该比较地址大小 —— 堆与镜像的相对位置因客户端而异。
		// 应当验证"这个指针指向一块已提交、可读的内存"，这与
		// verify_player_object() 里做的事一致，只是那里也用错了同一条比较。
		// ================================================================
		const bool playerOk{ is_readable_pointer(player) };

		// heroList 有内容时优先（能给敌方/友方换肤）；否则只要有 player 就允许
		// 下发"自己"的皮肤 —— 而"自己的皮肤"正是本次交付要验证的目标。
		const bool heroListOk{ listReady };
		const bool inMatch{ playerOk };

		// ---- 第一层：换肤下发（需要 GameClient + 英雄/小兵列表）----
		//
		// 【2026-12-05】偏移探针必须在这里跑，而不是只挂在 init() 里。
		// init() 只有在"对象数量变化或 forceApply"时才被调用，而国服上
		// SIG_CHARDATASTACK 给出的是绝对地址，第一次进 init() 就已经被守卫拒绝。
		// 放到 render() 里，只要 player 一出现就会测一次，不依赖任何调用顺序。
		// 【2026-12-06】守卫改成"三个偏移是否齐全"，与 probe_character_data_stack
		// 内部的完成判据保持一致。只判 stackOffsetProbed 的话，探针第一次
		// 只拿到 field/baseSkin 就置位 true，这里就再也不调它了 ——
		// skin 偏移永远是 0，set_skin() 拒绝写入，换肤看着"测到了"却不生效。
		if (player && (cheatManager.memory->stackOffsetProbe == 0
			|| cheatManager.memory->baseSkinOffsetProbe == 0
			|| offsets::AIBaseCommon::CharacterDataStack_Skin == 0)) {
			const auto ok{ cheatManager.memory->probe_character_data_stack(player) };
			r3nz_hb::logv("render: stack offset probe", "ok", ok ? 1 : 0);
			r3nz_hb::logv("render: stack offset final", "off",
				static_cast<long long>(offsets::AIBaseCommon::CharacterDataStack));
			r3nz_hb::logv("render: stack skin offset", "off",
				static_cast<long long>(offsets::AIBaseCommon::CharacterDataStack_Skin));
		}

		// 【2026-12-06】列表指针探针，必须在 stack 偏移确定**之后**跑：
		// 它靠 CharacterDataStack 读元素的模型名来判断"这个列表装的是不是英雄"。
		// SIG_HEROLIST / SIG_MINIONLIST / SIG_TURRETLIST 在国服全部 resolved=0，
		// 没有这一步，其他英雄 / 小兵 / 防御塔 / 野怪四类换肤永远是死代码。
		//
		// 【2026-12-07 卡顿修复】probe_manager_lists() 现在是**非阻塞**的：
		// 它只负责起一个后台线程，自己立刻返回。
		//
		// 真机 pid=3044 实测旧实现同步扫描 97823 个槽位、耗时 3.7 秒，
		// 全部发生在渲染线程 tid=8280 上 —— 这就是"非常明显的卡顿"。
		// 扫描期间游戏画面与菜单一起冻结，而那正是玩家刚进对局的时刻。
		if (player && cheatManager.memory->stackOffsetProbe != 0
			&& !cheatManager.memory->listProbed) {
			const auto ok{ cheatManager.memory->probe_manager_lists(player) };
			// 【2026-12-10 卡顿修复】这两条日志原来每次进入本块都写，而本块在
			// listProbed 落定之前**每帧**都会进 —— 真机日志里 107 秒 184 帧
			// 对应 184 组日志，等于每帧两次 CreateFile+WriteFile+CloseHandle，
			// 而落点之一就在游戏目录（会被安全软件实时扫描）。
			// 现在只在"返回值或已装数量真的变了"时才写。
			static std::int32_t lastOk{ -1 };
			static long long lastInstalled{ -1 };
			const long long installed{ static_cast<long long>(cheatManager.memory->listProbeFound) };
			const std::int32_t okNow{ ok ? 1 : 0 };
			if (okNow != lastOk || installed != lastInstalled) {
				lastOk = okNow;
				lastInstalled = installed;
				r3nz_hb::logv("render: list probe", "ok", okNow);
				r3nz_hb::logv("render: list probe installed", "n", installed);
			}
		}
		// 扫描线程结束后把状态落定（O(1)，不阻塞）。
		if (cheatManager.memory->listProbeRunning == 0)
			cheatManager.memory->finish_list_probe();

		if (inMatch) {
			// M4: 旧实现每帧都调 init()，对每个 hero/minion 反复下发同一皮肤，
			// 产生大量重复的内存写入（可被观测的写入热点）。
			// 现在只在"对象数量变化"或"手动请求"时才真正下发。
			static std::uint32_t lastHeroCount{ 0 };

			const auto heroes{ cheatManager.memory->heroList };

			const std::uint32_t heroCount{ heroes ? static_cast<std::uint32_t>(heroes->length) : 0u };

			// 【2026-12-07 可观测性】把"为什么进不进 init"写出来。
			//
			// 真机日志（pid=15052）里 `Hooks::init` 的任何一行都没有出现，
			// 而 `render: list probe ok=1` 有 —— 说明这段 `if (inMatch)` 没进。
			// 但只靠"没日志"无法区分"没进"与"进了但提前 return"，
			// 所以先把三个判据各自的值打出来，一次定位。
			{
				static bool logged{ false };
				if (!logged) {
					logged = true;
					r3nz_hb::logv("render: inMatch", "v", inMatch ? 1 : 0);
					r3nz_hb::logv("render: playerOk", "v", playerOk ? 1 : 0);
					r3nz_hb::logv("render: listReady", "v", listReady ? 1 : 0);
					r3nz_hb::logv("render: heroCount", "n", static_cast<long long>(heroCount));
				}
			}

			// 【2026-12-04】这里用 hasPendingForceApply()（只读）而不是 consumeForceApply()。
			// 原写法在这里 consume 一次，随后 init() 内部再 consume 一次，
			// 第二次必然拿到 false —— 重下发永远不会发生。这正是本缺陷的第二层成因。
			// 现在：render() 只判断"要不要进 init()"，标志的消费交给 init() 自己。
			// 【2026-12-10 卡顿修复】触发条件从 `!=` 改成 `>`。
			//
			// 数量**减少**（单位死亡、列表被清空）不需要重新下发皮肤；
			// 而 `!=` 会把"46 -> 0 -> 46"这种摆动算成两次变化，
			// 每摆一次就调一次 init()。真机日志 pid=25232 里 22 秒 50 次
			// "render: calling init()" 就是 refresh_runtime_pointers() 每 3 秒
			// 把 heroList 清空再被探针装回造成的（同时已修该处）。
			// lastHeroCount 仍在块内更新，所以减少时也能记住新基线。
			// 【2027-01-01 清理】小兵/防御塔/野怪列表已随 docs/30 移除，
			// 不再读取 minionList 作为触发条件（heroList 单独即可）。
			if (heroCount > lastHeroCount
				|| cheatManager.hooks->hasPendingForceApply()) {
				lastHeroCount = heroCount;
				r3nz_hb::log("render: calling init()");
				cheatManager.hooks->init();
			}
		} else {
			// inMatch 为 false 时也要留痕，否则"整段没跑"和"跑了但内部 return"
			// 在日志上无法区分 —— 这个歧义已经让排查多花了一轮。
			static bool logged{ false };
			if (!logged) {
				logged = true;
				r3nz_hb::logv("render: inMatch false, init skipped (playerOk)", "v", playerOk ? 1 : 0);
			}
		}

		// ---- 第一点五层：死亡重生后皮肤重置的自愈（2026-12-07）----
		// 放在 init() 判定之外：init() 只在列表长度变化或 forceApply 时才跑，
		// 而"重生后外观回到默认皮肤"这件事不会改变任何列表长度。
		reapply_if_drifted();

		// ---- 第二层：菜单渲染（只依赖 D3D，永远执行）----
		// 【2026-12-05】这里加一次性打点：Present 已经在跑（FIRST CALL 已证实），
		// 所以如果菜单还是不出来，只可能是下面三个条件之一不满足。
		// 把它们各自的存在性写成证据，避免继续猜。
		{
			static bool logged{ false };
			if (!logged) {
				logged = true;
				r3nz_hb::log("render: state snapshot");
				r3nz_hb::logv("render: is_open", "v", cheatManager.gui->is_open ? 1 : 0);
				r3nz_hb::log(rtv_state());
			}
		}
		if (cheatManager.gui->is_open && main_render_target_view && d3d11_device_context) {
			// 【2026-12-05】菜单内容用 SEH 包住，但**帧边界放在保护层之外**。
			//
			// 踩过的坑：把 SEH 放进 GUI::render() 内部，一旦菜单中途访问冲突，
			// ImGui::NewFrame 已经执行而 EndFrame 没执行 —— ImGui 内部状态机
			// 就此失衡，后续每帧都会断言/挂死，表现为"日志停在 all conditions met"。
			//
			// 正确分层：
			//   NewFrame / EndFrame / Render / Present 这些配对操作 -> 不受保护
			//   只包住"往帧里塞控件"这一段 -> 崩了也只是一帧内容缺失，
			//   帧本身仍然正常结束，ImGui 状态始终一致。
			::ImGui_ImplDX11_NewFrame();
			::ImGui_ImplWin32_NewFrame();
			ImGui::NewFrame();

			// 【2026-12-05】自检窗口已移除。
			//
			// 它当初的作用是分层定位："能画出来 -> ImGui/D3D 链路是通的"。
			// 现在这个结论已经成立（真机日志里 FIRST DRAW 稳定出现），
			// 再留一个显示 "render path is alive" 的调试窗口只会：
			//   · 出现在用户菜单左上角，与正式界面重叠（截图已证实）
			//   · 让界面看起来像半成品
			//
			// 分层定位的能力不丢：帧是否真的在画，由 render() 里
			// FIRST DRAW 那条心跳日志继续记录，不需要可见窗口。

			build_menu_seh();

			ImGui::EndFrame();
			ImGui::Render();
			d3d11_device_context->OMSetRenderTargets(1, &main_render_target_view, nullptr);
			::ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

			static bool drewOnce{ false };
			if (!drewOnce) {
				drewOnce = true;
				r3nz_hb::log("render: FIRST DRAW executed (menu should be visible)");
			}
		}
	}

	struct dxgi_present {
		static long WINAPI hooked(IDXGISwapChain* p_swap_chain, UINT sync_interval, UINT flags) noexcept
		{
			// 【2026-12-05】首帧心跳：证明 Present 挂钩真的生效了。
			// 这是"菜单为什么没出现"最关键的判据：
			// 有这行 -> 挂钩成功，问题在 ImGui 初始化或渲染条件
			// 没这行 -> 挂钩没生效，问题在交换链获取或虚表修改
			static bool first{ true };
			if (first) {
				first = false;
				r3nz_hb::log("dxgi_present::hooked FIRST CALL (render hook works)");
			}

			std::call_once(init_device, [&]() {
				r3nz_hb::log("init_device lambda enter");
				init_imgui(p_swap_chain);
				r3nz_hb::log("init_imgui returned");
			});
			render();
			return m_original(p_swap_chain, sync_interval, flags);
		}
		static decltype(&hooked) m_original;
	};
	decltype(dxgi_present::m_original) dxgi_present::m_original;

	struct dxgi_resize_buffers {
		static long WINAPI hooked(IDXGISwapChain* p_swap_chain, UINT buffer_count, UINT width, UINT height, DXGI_FORMAT new_format, UINT swap_chain_flags) noexcept
		{
			if (main_render_target_view) { main_render_target_view->Release(); main_render_target_view = nullptr; }
			const auto hr{ m_original(p_swap_chain, buffer_count, width, height, new_format, swap_chain_flags) };
			create_render_target();
			return hr;
		}
		static decltype(&hooked) m_original;
	};
	decltype(dxgi_resize_buffers::m_original) dxgi_resize_buffers::m_original;

	// =======================================================================
	// 【2026-12-05】自建 D3D11 交换链，为 Hooks::install 提供可挂钩的 swapChain
	//
	// 【为什么必须这样做】
	// 原实现靠 materialRegistry + SwapChain 偏移取交换链，这条链需要：
	//     SIG_MATREGISTRY (hits=0)  ->  materialRegistry
	//     -> SIG_SWAPCHAIN (有命中)  ->  swapChain
	// materialRegistry 那条码在国服 hits=0，整条链断掉 -> swapChain == nullptr
	// -> Hooks::install() 直接跳过 -> 没有 ImGui -> Insert 无反应。
	//
	// 但挂钩**根本不需要游戏自己的交换链对象**：
	// 所有 IDXGISwapChain 实例共享同一份虚表，所以只要拿到任意一个实例
	// （包括我们自己造的临时实例）就能拿到 Present/ResizeBuffers 的真实地址，
	// 再用 vmt_smart_hook 就地改虚表项即可。虚表是进程级共享的，
	// 改一次，游戏自己的交换链也会走我们的回调。
	//
	// 代价：临时创建一个隐藏窗口 + D3D11 设备（用完立即销毁）
	// 收益：彻底摆脱对两个失效特征码的依赖
	// =======================================================================
	namespace self_hook {
		// 保存自己在虚表里占位的位置，并持有原始函数指针
		bool resolved{ false };

		// 【2026-12-05 关键修复】临时对象必须**活到进程结束**。
		//
		// 真机事故（15:25:39）：游戏日志停在 "X3D: Focus Gained"，之后渲染器再无输出。
		// 我们的 install 发生在 39.296~39.363，而游戏自己的
		// rr3dRenderLayer::InitDevice 在 39.336 前后 —— 两段完全重叠。
		//
		// 原来的写法是"创建临时设备 -> 改虚表 -> Release ctx/dev -> DestroyWindow"，
		// 注释还写着"故意不 Release sc"。这是自相矛盾的：
		//   · sc 仍然绑定那个 hwnd
		//   · 却把 hwnd 销毁了、类也注销了
		// DXGI 内部状态就此不一致，而游戏紧接着要完成自己的设备初始化 ——
		// 在核显（共用显存）上，这种时序几乎必然把游戏的初始化打挂。
		//
		// 现在的规则：
		//   1. 临时窗口与交换链**一直保留**（隐藏的 100x100 窗口，代价可忽略）
		//   2. 不再 DestroyWindow / UnregisterClass
		//   3. 设备优先用 WARP（软件光栅器）：它**不占用硬件适配器**，
		//      不会和游戏抢 GPU；而 IDXGISwapChain 的虚表由 dxgi.dll 静态定义，
		//      与驱动无关，所以拿到的 Present/ResizeBuffers 地址照样有效。
		HWND kept_hwnd{ nullptr };
		IDXGISwapChain* kept_sc{ nullptr };
		ID3D11Device* kept_dev{ nullptr };
		ID3D11DeviceContext* kept_ctx{ nullptr };

		// 临时窗口的消息处理（只为让 CreateWindow 成功）
		static LRESULT CALLBACK dummy_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) noexcept
		{
			return ::DefWindowProcW(h, m, w, l);
		}

		// 用一个临时交换链把"虚表里的 Present/ResizeBuffers"填进 m_original，
		// 并把同一条虚表项改成我们的 hooked。返回 false 表示环境不支持 D3D11。
		bool install_swapchain_hooks() noexcept
		{
			if (resolved)
				return true;

			WNDCLASSEXW wc{};
			wc.cbSize = sizeof(wc);
			wc.lpfnWndProc = dummy_wndproc;
			wc.hInstance = ::GetModuleHandleW(nullptr);
			wc.lpszClassName = r3nz_window::kDummyClass;
			::RegisterClassExW(&wc);   // 已注册会失败，忽略

			const HWND hwnd{ ::CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
				0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr) };
			if (!hwnd) {
				cheatManager.logger->addLog("self_hook: 临时窗口创建失败。\n");
				return false;
			}

			DXGI_SWAP_CHAIN_DESC sd{};
			sd.BufferCount = 1;
			sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
			sd.OutputWindow = hwnd;
			sd.SampleDesc.Count = 1;
			sd.Windowed = TRUE;

			IDXGISwapChain* sc{ nullptr };
			ID3D11Device* dev{ nullptr };
			ID3D11DeviceContext* ctx{ nullptr };

			// 【2026-12-05】优先用 WARP（软件光栅器）建临时设备。
			//
			// 理由：我们的目的**只是拿到 dxgi.dll 里 Present/ResizeBuffers 的
			// 函数地址**，这两个地址由 IDXGISwapChain 的虚表决定，而该虚表是
			// dxgi.dll 静态定义的，与用哪种驱动无关。
			// 用 WARP 的收益是：**不占用硬件适配器**，不与游戏抢 GPU/显存，
			// 也不会在核显上触发全屏独占相关的一致性检查。
			//
			// 真机上 HARDWARE 版本把游戏初始化打挂了（游戏日志停在
			// "X3D: Focus Gained"），所以这里必须退到 WARP。
			HRESULT hr{ ::D3D11CreateDeviceAndSwapChain(
				nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
				D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx) };

			if (FAILED(hr) || !sc) {
				// WARP 不可用时才退回硬件；这属于兜底，不再作为首选。
				r3nz_hb::log("self_hook: WARP device failed, trying HARDWARE");
				if (sc) { sc->Release(); sc = nullptr; }
				if (ctx) { ctx->Release(); ctx = nullptr; }
				if (dev) { dev->Release(); dev = nullptr; }
				hr = ::D3D11CreateDeviceAndSwapChain(
					nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
					D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
			}

			bool ok{ false };
			if (SUCCEEDED(hr) && sc) {
				r3nz_hb::log("self_hook: temp device created (vtable source acquired)");
				// ============================================================
				// 【2026-12-05 关键修复】必须**原地改写共享虚表**，不能用 vmt_smart_hook
				//
				// 真机证据（pid=16116）：
				//     Hooks::install: self_hook SUCCEEDED
				//     但整份日志里没有 "FIRST CALL"
				// 说明挂钩"装上了"却从未被调用。
				//
				// 原因：vmt_smart_hook 的实现是"给单个对象换一份新虚表"：
				//     m_new_vmt = new void*[size+1];   // 复制
				//     *vtbl = m_new_vmt;               // 只改这一个对象
				// 它只影响传入的那个实例。我们传的是临时交换链，
				// 游戏自己的交换链虚表指针仍指向原表 —— 永远不走我们的回调。
				//
				// 正确做法：直接改**共享虚表本身**那两项。
				// IDXGISwapChain 的所有实例共用同一份 vtable（由 dxgi.dll 静态定义），
				// 改一次，进程内所有交换链（包括游戏的）全部生效。
				// ============================================================
				void** vmt{ *reinterpret_cast<void***>(sc) };

				// 先记下原始 Present / ResizeBuffers，作为转发目标
				dxgi_present::m_original =
					reinterpret_cast<decltype(dxgi_present::m_original)>(vmt[8]);
				dxgi_resize_buffers::m_original =
					reinterpret_cast<decltype(dxgi_resize_buffers::m_original)>(vmt[13]);

				// 虚表所在页通常是只读的，先放开写权限
				DWORD oldProtect{ 0 };
				if (::VirtualProtect(&vmt[8], sizeof(void*) * 6, PAGE_READWRITE, &oldProtect)) {
					// 8 和 13 相距 5 项，一次 VirtualProtect 覆盖 [8,13] 区间不够，
					// 单独处理 13
					vmt[8] = reinterpret_cast<void*>(&dxgi_present::hooked);

					DWORD old2{ 0 };
					if (::VirtualProtect(&vmt[13], sizeof(void*), PAGE_READWRITE, &old2)) {
						vmt[13] = reinterpret_cast<void*>(&dxgi_resize_buffers::hooked);
						::VirtualProtect(&vmt[13], sizeof(void*), old2, &old2);
					}

					::VirtualProtect(&vmt[8], sizeof(void*) * 6, oldProtect, &oldProtect);
					ok = true;
					resolved = true;      // 防止重复挂钩（第二次会拿到自己的 hooked 当 original）
					cheatManager.logger->addLog(
						"self_hook: 已原地改写共享虚表（对所有交换链生效）。\n");
				} else {
					cheatManager.logger->addLog("self_hook: 虚表不可写，挂钩失败。\n");
				}
			} else {
				cheatManager.logger->addLog("self_hook: D3D11 临时设备创建失败（可能 DX9）。\n");
			}

			// 【2026-12-05】不再释放/销毁任何临时对象。
			//
			// sc 与 hwnd 是绑定关系：销毁窗口而保留交换链，会让 DXGI 内部
			// 状态不一致。真机上这直接把游戏的渲染器初始化打挂了。
			// 现在把它们挂到 namespace 作用域，活到进程结束：
			//   · hwnd 从不 ShowWindow，是不可见的 100x100 窗口，无感知
			//   · 不 Release dev/ctx：它们跟随设备销毁时机，交给进程退出
			if (ok) {
				kept_hwnd = hwnd;
				kept_sc = sc;
				kept_dev = dev;
				kept_ctx = ctx;
				r3nz_hb::log("self_hook: temp objects kept alive (no destroy, prevents DXGI state mismatch)");
			} else {
				// 失败路径：此时虚表没被改，可以安全释放
				if (ctx) ctx->Release();
				if (dev) dev->Release();
				if (sc) sc->Release();
				::DestroyWindow(hwnd);
				::UnregisterClassW(r3nz_window::kDummyClass, wc.hInstance);
			}

			return ok;
		}
	};
};

// 【2026-12-07 移除】changeModelForObject / safe_is_lane_minion /
// safe_gold_redirect_target / changeSkinForObject 随小兵·防御塔·野怪·饰品
// 换肤一并删除。它们只服务那四类下发，现已无调用点。
// 完整实现见 commit 70da1b5 之前的 git 历史。


// 【2026-12-05】player 实证校验。必须独立成函数：
// __try 不能与需要栈展开的 C++ 对象（Hooks::init 里有 std::string /
// std::ranges）共存于同一函数体，否则 C2712 编译失败。
static AIBaseCommon* verify_player_object(AIBaseCommon* player, std::uintptr_t base) noexcept
{
	if (!player)
		return nullptr;

	// 【2026-12-07 修复】原判据 `player <= base` 直接拒绝。
	// 真机 player=0x94E02010 而 base=0x140000000，堆地址小于镜像基址，
	// 于是每个玩家对象都被这条判据否掉 —— 与 render() 里 playerOk 是同一个错误。
	// 改为"指针可读"这一与布局无关的检查；`base` 仅用于判断模块是否已解析。
	if (base == 0)
		return nullptr;
	if (!is_readable_pointer(player, 0x40))
		return nullptr;

	// 【2026-12-05 崩溃修复】在任何解引用之前拒绝不可用的字段偏移。
	//
	// 真机事故：SIG_CHARDATASTACK 命中的是栈上局部变量的 lea，被当成 RVA 存进
	// offsets::AIBaseCommon::CharacterDataStack（= 0x1402D0F1A）。旧代码在这里
	// 解引用 player+5.4GB，SEH 兜住了，但**每帧一次**，代价是明显卡顿，最终把
	// ImGui 帧状态搞坏导致游戏闪退重连。
	//
	// 提前拒绝的收益：一次判断代替每帧一次异常分发。
	if (!AIBaseCommon::stack_offset_usable()) {
		static bool once{ false };
		if (!once) {
			once = true;
			r3nz_hb::logv("verify_player_object: stack offset unusable",
				"off", static_cast<long long>(offsets::AIBaseCommon::CharacterDataStack));
		}
		return nullptr;
	}

	__try {
		const auto stack{ player->get_character_data_stack() };
		if (!stack)
			return nullptr;
		const char* model{ player->get_model_str() };
		if (!model)
			return nullptr;

		// 首字节必须是字母：英雄模型名都以大写字母开头
		const volatile char first{ model[0] };
		if (first < 'A' || first > 'Z')
			return nullptr;

		// 长度与字符集：模型名只含字母/数字/下划线
		int len{ 0 };
		for (; len < 40; ++len) {
			const char c{ model[len] };
			if (c == 0)
				break;
			const bool ok{ (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
				|| (c >= '0' && c <= '9') || c == '_' };
			if (!ok)
				return nullptr;
		}
		if (len < 3 || len >= 40)
			return nullptr;

		const auto skin{ stack->get_skin() };
		if (skin < 0 || skin > 200)
			return nullptr;

		return player;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return nullptr;
	}
}

// 【2026-12-05】heroList 实证校验。与 verify_player_object 同理：
// __try 必须独立成函数；且 heroList 同样可能来自形状兜底，是未验证指针。
// 判据：length 在 1..64（一场对局最多 10 个英雄 + 若干训练假人），
//       且 list 数组前 4 个指针可读。
static bool verify_hero_list(ManagerTemplate<AIHero>* list, std::uintptr_t base) noexcept
{
	// 【2026-12-07 修复】同 verify_player_object：不再用 `list <= base` 判有效性。
	// 堆地址可以小于镜像基址，那条比较会把合法的 heroList 全部否掉。
	if (!list || base == 0)
		return false;
	if (!is_readable_pointer(list, 0x18))
		return false;

	__try {
		const auto len{ list->length };
		if (len <= 0 || len > 64)
			return false;
		if (!list->list)
			return false;
		// 抽查首项：必须是可读的堆指针
		const auto first{ list->list[0] };
		if (!first)
			return false;
		if (!is_readable_pointer(first, 0x40))
			return false;
		const volatile std::uintptr_t v{ *reinterpret_cast<const std::uintptr_t*>(first) };
		(void)v;
		return true;
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return false;
	}
}


void Hooks::init() noexcept
{
	const auto rawPlayer{ cheatManager.memory->localPlayer };
	const auto heroes{ cheatManager.memory->heroList };

	// 【2026-12-05 关键修正】gameState 级联失效不能当作"无事可做"。
	//
	// 真机报告（artifacts/r3nz_sig_20261205_1548.log）实测：
	//     [SIG_PLAYER]     hits=0   resolved=0     <- localPlayer == nullptr
	//     [SIG_HEROLIST]   hits=0   resolved=0     <- heroList  == nullptr
	//     [SIG_SKINID]     hits=0   resolved=0
	//     [SIG_CHAMPIONMGR] hits=1  resolved=1     <- 这条通了
	//
	// 上一版在这里写 `if (!player) return;`，于是 player 一空整个函数直接退出，
	// 连"给其他英雄换肤"和快捷键的路径也一并死掉 ——
	// 这正是用户反馈"全局换肤和快捷键都不改变皮肤"的直接原因。
	//
	// 现在的规则：**任何一路可用就继续**，不要因为某一路缺失就全盘放弃。
	//   · player 可用        -> 能给自己换肤
	//   · heroList 可用      -> 能给敌方/友方换肤
	//   · 两者都不可用       -> 才真正无事可做
	const bool haveHeroes{ verify_hero_list(heroes, cheatManager.memory->base) };

	{
		static bool logged{ false };
		if (!logged) {
			logged = true;
			r3nz_hb::logv("Hooks::init reachability player", "v", rawPlayer ? 1 : 0);
			r3nz_hb::logv("Hooks::init reachability heroes", "v", haveHeroes ? heroes->length : 0);
		}
	}

	// 【2026-12-05 安全护栏】形状兜底选出的 player 只是**候选**，必须实证。
	//
	// 报告实测 SIG_PLAYER hits=0，所以 localPlayer 是从"形状 + 结构"推断来的，
	// 可能选错。若它是野指针，下面 player->get_character_data_stack() 会踩空，
	// 而这段跑在 Present 回调里 —— 直接崩游戏。
	// 校验逻辑在 verify_player_object()（独立函数，SEH 限制见其注释）。
	// 【2026-12-05 崩溃修复 + 功能恢复】
	// 在做任何实证校验之前，先在进程内测出 CharacterDataStack 的字段偏移。
	//
	// 为什么必须在 verify_player_object 之前：后面的每个校验与每次换肤都依赖
	// player + offsets::AIBaseCommon::CharacterDataStack。国服这条特征码命中的
	// 是栈上局部变量的 lea（得到 0x1402D0F1A 这种绝对地址），必须先换成实测值，
	// 否则整条链要么踩野指针，要么被守卫全部拒绝（表现为"换肤完全不生效"）。
	{
		static bool probedOnce{ false };
		if (!probedOnce && rawPlayer) {
			probedOnce = true;
			const auto ok{ cheatManager.memory->probe_character_data_stack(rawPlayer) };
			r3nz_hb::logv("Hooks::init stack offset probe", "ok", ok ? 1 : 0);
			r3nz_hb::logv("Hooks::init stack offset final", "off",
				static_cast<long long>(offsets::AIBaseCommon::CharacterDataStack));
		}
	}

	const auto verified{ verify_player_object(rawPlayer, cheatManager.memory->base) };

	{
		static bool logged{ false };
		if (!logged) {
			logged = true;
			r3nz_hb::logv("Hooks::init playerVerified", "v", verified ? 1 : 0);
			r3nz_hb::logv("Hooks::init player was nonnull", "v", rawPlayer ? 1 : 0);
		}
	}

	if (!verified && !haveHeroes) {
		static bool once{ false };
		if (!once) {
			once = true;
			r3nz_hb::log("Hooks::init skipped: player unverified and heroList unavailable");
		}
		return;
	}

	// 从这里开始，所有下发只使用 verified —— 未经验证的指针绝不交给
	// change_skin / get_character_data_stack / get_team。
	const auto player{ verified };

	// ====================================================================
	// 【2026-12-28 issue #4】按英雄恢复上次保存的皮肤选择。
	//
	// 为什么不在 Config::load() 里做：load() 在 DllAttach 早期、Search 之前
	// 调用，那时 localPlayer 尚未解析（stack 偏移也没测出），按模型名读 key
	// 的分支根本进不去 → 每次进游戏都是默认皮肤，必须手动重选。
	// 这里等 player 通过实证、模型名可读后再读，并交给下面的 forceApply
	// 正常下发（首帧 forceApply 初值就是 true）。
	//
	// 只在该英雄首次被确认时恢复一次（lastRestoredHash 守卫）：否则后续
	// 每次 init() 都会把用户本局刚改的选择覆盖回旧记录。
	// ====================================================================
	if (player) {
		if (const auto model{ player->get_model_str() }; model && model[0]) {
			static std::uint64_t lastRestoredHash{ 0 };
			const auto modelHash{ fnv::hash_runtime(model) };
			if (modelHash != lastRestoredHash) {
				lastRestoredHash = modelHash;
				auto saved{ cheatManager.config->saved_skin_index_for_model(model) };
				const auto& values{ cheatManager.database->champions_skins[modelHash] };
				if (saved < 0 || static_cast<std::size_t>(saved) > values.size()) {
					r3nz_hb::logv("config: saved skin out of range, reset to default", "saved", saved);
					saved = 0;
				}
				cheatManager.config->current_combo_skin_index = saved;
				r3nz_hb::logv("config: restored saved skin for champion", "idx", saved);
				cheatManager.hooks->requestForceApply();
			}
		}
	}

	// 【2026-12-06 崩溃修复】verified 只证明 player 指针及其 model 可读，
	// 但下面所有下发仍然会反复调 get_character_data_stack()。该函数在字段
	// 偏移不可用时返回 nullptr，原实现在这里直接链式解引用 -> 空指针。
	// 入口处取一次，判空后全局复用。
	const auto playerStack{ player ? player->get_character_data_stack() : nullptr };

	static const auto playerHash{
		playerStack ? fnv::hash_runtime(player->get_model_str() ? player->get_model_str() : "") : 0u };

	// 【2026-12-04 修复】原实现是 std::call_once(change_skins, ...)，
	// 这意味着"给自己和队友/敌人下发皮肤"这段逻辑在整个进程生命周期里**只会执行一次**。
	//
	// 缺陷表现（可推演，且与 GUI 行为一致）：
	//   · Hooks::render() 在 heroCount 变化时才调 init()；
	//   · 即使调到了 init()，call_once 的 lambda 也只在第一次真正跑；
	//   · GUI 里 "Current Skin" 下拉框走的是 player->change_skin() 直接下发，
	//     所以"给自己换肤"看起来是好的 —— 掩盖了这个缺陷；
	//   · 但"给队友/敌人换肤"和"Quick Skin Change"依赖 config 数组重下发，
	//     一旦首次 init() 之后 config 被改，就再也下发不出去。
	//   · 更糟的是 Hooks::requestForceApply() 写了却没人调用（见 GUI.cpp 修复），
	//     所以 forceApply 除了首帧那次之外永远是 false，重下发路径完全死掉。
	//
	// 修复：把"一次性"改成"由 forceApply 显式驱动"。
	//   · forceApply 初值为 true（首帧必须下发一次），语义与原 call_once 首次行为等价；
	//   · 之后只有 GUI 在用户真正改动选择时调 requestForceApply() 才再跑；
	//   · change_skin() 内部已有幂等短路（skin/model 相同直接 return），
	//     所以重复执行不会产生额外的内存写入，M4 的"减少写入"目标仍然成立。
	if (cheatManager.hooks->consumeForceApply()) {
		r3nz_hb::logv("Hooks::init forceApply idx", "v", cheatManager.config->current_combo_skin_index);

		if (player && playerStack) {
			if (cheatManager.config->current_combo_skin_index > 0) {
				// 【2027-01-02 issue #5】改走 resolve_skins：进对局时若玩家
				// 已处于变身形态（模型名是形态名），也能回表到基础英雄的皮肤表。
				SkinDatabase::resolved_skins rs{};
				const char* selfModel{ player->get_model_str() };
				if (!cheatManager.database->resolve_skins(selfModel, rs)
					|| !rs.values || rs.values->empty()) {
					char skipDetail[96]{};
					wsprintfA(skipDetail, "model=%s", selfModel ? selfModel : "(null)");
					r3nz_hb::log("Hooks::init self SKIP: no skin table for model", skipDetail);
				} else {
					const auto idx{ cheatManager.config->current_combo_skin_index - 1 };
					if (idx >= 0 && static_cast<std::size_t>(idx) < rs.values->size()) {
						r3nz_hb::log("Hooks::init -> player->change_skin (self)");
						player->change_skin(selfModel, (*rs.values)[idx].skin_id);
						r3nz_hb::log("Hooks::init -> player->change_skin returned");
					} else {
						// 兜底表里没有当前英雄时，这里会越界。记下来，绝不静默。
						r3nz_hb::logv("Hooks::init self SKIP: index out of range", "values", static_cast<long long>(rs.values->size()));
					}
				}
			} else {
				r3nz_hb::log("Hooks::init self SKIP: combo index is 0 (default skin selected)");
			}
		}

		const auto my_team{ player ? player->get_team() : 100 };
		for (std::int32_t i{ 0 }; haveHeroes && i < heroes->length; ++i) {
			const auto hero{ heroes->list[i] };
			if (!hero || hero == player)
				continue;

			// 【2026-12-06】每个 hero 的 stack 单独取、单独判空。
			const auto heroStack{ hero->get_character_data_stack() };
			if (!heroStack)
				continue;

			const auto champion_name_hash{ fnv::hash_runtime(hero->get_model_str() ? hero->get_model_str() : "") };
			if (champion_name_hash == FNV("PracticeTool_TargetDummy"))
				continue;

			const auto is_enemy{ my_team != hero->get_team() };
			const auto& config_array{ is_enemy ? cheatManager.config->current_combo_enemy_skin_index : cheatManager.config->current_combo_ally_skin_index };
			const auto config_entry{ config_array.find(champion_name_hash) };
			if (config_entry == config_array.end())
				continue;

			if (config_entry->second > 0) {
				const auto& values = cheatManager.database->champions_skins[champion_name_hash];
				// 【2026-12-06】补下标上界校验：config 里的序号可能大于表长
				// （换过版本、或表里该英雄条目变少），原实现直接 -1 取值越界。
				const auto idx{ config_entry->second - 1 };
				if (idx >= 0 && static_cast<std::size_t>(idx) < values.size())
					hero->change_skin(values[idx].model_name, values[idx].skin_id);
			}
		}
	}

	// 第二段：保持 stack 与 base_skin 一致（变形英雄的第二次形态）。
	// 【2026-12-05】加 haveHeroes 守卫：heroList 缺失时这一段无意义且会崩。
	for (std::int32_t i{ 0 }; haveHeroes && i < heroes->length; ++i) {
		const auto hero{ heroes->list[i] };
		if (!hero)
			continue;

		const auto heroStack{ hero->get_character_data_stack() };
		if (!heroStack)
			continue;

		if (CharacterDataStack::layout_verified() && !heroStack->stack.empty()) {
			// Viego transforms into another champion as 2nd form, our own skin's id may not match for every champion. (same problem exists in sylas) 
			if (const auto championName{ fnv::hash_runtime(hero->get_model_str() ? hero->get_model_str() : "") }; championName == FNV("Viego") || championName == FNV("Sylas"))
				continue;

			const auto baseSkin{ heroStack->get_skin() };
			if (auto& stack{ heroStack->stack.front() }; stack.skin != baseSkin) {
				stack.skin = baseSkin;
				heroStack->update(true);
			}
		}
	}

	// ===================================================================
	// 【2026-12-07 移除】小兵 / 防御塔 / 野怪 / 饰品换肤整段删除
	//
	// 移除原因：真机实测只有**英雄换肤**生效。这三类经多轮修复
	// （doc 23/24/25：init() 从未被调用、minionList 装成眼位底座、
	// 探针同步扫描卡顿）仍然观察不到外观变化，根因指向国服
	// list 特征码 hits=0 导致的对象列表定位不可靠 —— 这不是再改几行
	// 能解决的问题，继续保留只会让用户以为"选了没反应"是 bug。
	//
	// 保留的东西：
	//   · heroList 路径（本函数上半部分）—— 已实测生效
	//   · list_probe.cpp —— 仍需要它定位 heroList
	//   · safe_is_lane_minion() / safe_gold_redirect_target() —— 已无调用点，
	//     随本轮一并删除（见下）
	//
	// 若将来要恢复：git 历史里有完整实现，commit 70da1b5 之前可用。
	// ===================================================================
}

void Hooks::install() noexcept
{
	// 【2026-12-05】挂钩路径必须写心跳。
	// 之前只用 logger->addLog()（写到 GUI），而 GUI 需要挂钩成功才能显示，
	// 于是"挂钩失败"这件事在任何地方都看不到 —— 鸡生蛋循环。
	// 现在每个分支都写 %TEMP%\r3nz_dll.log，凭日志就能定位卡在哪一步。
	r3nz_hb::log("Hooks::install enter");

	bool hooked{ false };

	r3nz_hb::log(cheatManager.memory->swapChain
		? "Hooks::install: game swapChain present"
		: "Hooks::install: game swapChain NULL (will self-build)");

	if (cheatManager.memory->swapChain) {
		swap_chain_vmt = std::make_unique<::vmt_smart_hook>(cheatManager.memory->swapChain);
		swap_chain_vmt->apply_hook<d3d_vtable::dxgi_present>(8);
		swap_chain_vmt->apply_hook<d3d_vtable::dxgi_resize_buffers>(13);
		cheatManager.logger->addLog("DX11 已挂钩（游戏交换链）!\n");
		r3nz_hb::log("Hooks::install: hooked via GAME swapchain");
		hooked = true;
	}

	// 【2026-12-05】游戏交换链取不到时，走自建路径。
	//
	// 国服实测：materialRegistry 的特征码 hits=0，导致 swapChain == nullptr。
	// 但缺的只是"找到游戏那个交换链对象"，不是"挂钩能力"本身。
	// 交换链虚表是进程级共享的，用临时交换链改虚表项，游戏自己的交换链
	// 也会走我们的 Present 回调。
	if (!hooked) {
		cheatManager.logger->addLog(
			"游戏交换链不可用（MaterialRegistry 特征码未命中），"
			"改用自建交换链挂钩。\n");
		r3nz_hb::log("Hooks::install: trying self_hook");
		hooked = d3d_vtable::self_hook::install_swapchain_hooks();
		r3nz_hb::log(hooked
			? "Hooks::install: self_hook SUCCEEDED"
			: "Hooks::install: self_hook FAILED");
	}

	if (!hooked) {
		// C1: 旧实现是 MessageBoxA + ExitProcess —— 直接把游戏杀掉。
		// 渲染链完全取不到时应只降级（不挂 UI），让游戏正常运行。
		cheatManager.logger->addLog(
			"渲染链完全不可用。界面已禁用，游戏继续运行。\n");
		r3nz_hb::log("Hooks::install: NO RENDER HOOK - menu will NOT appear");
	}

	// 【注意】WndProc 的挂钩在 d3d_vtable::init_imgui() 里完成
	// （第一帧 Present 时执行），此处不再重复挂钩 ——
	// 重复挂钩会让 originalWndProc 指向自己的 wndProc，造成无限递归。
	r3nz_hb::log("Hooks::install done");
}

void Hooks::uninstall() noexcept
{
	// 【2026-12-05 修复空指针崩溃】GUI 里"强制关闭"按钮会调到这里。
	//
	// swap_chain_vmt 只在 install() 的**游戏交换链路径**里创建：
	//     if (cheatManager.memory->swapChain) { swap_chain_vmt = make_unique<...>(...); }
	// 而国服 SIG_MATREGISTRY 未命中 -> swapChain 恒为 nullptr ->
	// swap_chain_vmt 从来是空的 -> 这一行原来是 `->unhook()` 空指针解引用。
	// 也就是说国服点"强制关闭"必然崩游戏，且崩在用户主动操作上。
	if (swap_chain_vmt)
		swap_chain_vmt->unhook();

	// window 在 init_imgui 之前也可能为空（未找到窗口时）。
	//
	// 【2026-12-10 修复】这里原本是 SetWindowLongW（32 位参数），而安装时
	// 用的是 SetWindowLongPtr（580 行）。两者不配对：64 位进程里把 WndProc
	// 地址传进 LONG 参数会被截断，uninstall() 之后窗口过程恢复成一段垃圾
	// 地址，游戏下次收到窗口消息就会跳过去 —— 表现是按"强制关闭"后崩游戏。
	// 这也是构建里 C4244「从 LONG_PTR 转换到 LONG」的出处。
	if (cheatManager.memory->window && originalWndProc)
		::SetWindowLongPtrW(cheatManager.memory->window, GWLP_WNDPROC,
			reinterpret_cast<LONG_PTR>(originalWndProc));

	cheatManager.cheatState = false;
}

// 【2026-12-07】is_readable_pointer 的实现（声明在文件上方，见那里的说明）。
bool is_readable_pointer(const void* p, std::size_t need) noexcept
{
	const auto addr{ reinterpret_cast<std::uintptr_t>(p) };
	if (addr < 0x10000ull)
		return false;

	MEMORY_BASIC_INFORMATION mbi{};
	if (::VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
		return false;
	if (mbi.State != MEM_COMMIT)
		return false;
	if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))
		return false;

	const auto end{ reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize };
	return addr + need <= end;
}

