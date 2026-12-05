// d3d11_host.cpp -- controlled D3D11 Present host for hook verification.
//
// WHY THIS EXISTS
//   The real game requires an authenticated LoL session, so it cannot be run
//   on demand. But the single most uncertain claim in this project is:
//
//       "rewriting the shared IDXGISwapChain vtable in place makes the GAME's
//        swapchain call our Present hook"
//
//   That claim is testable without the game. This host creates a real
//   IDXGISwapChain via D3D11CreateDeviceAndSwapChain (exactly what the game
//   does: DX11, feature level 11.1 per the game's own r3dlog) and then calls
//   Present in a loop. It also LoadLibrary's the proxy DLL, whose payload
//   thread runs self_hook::install_swapchain_hooks().
//
//   Outcomes:
//     · "FIRST CALL" in r3nz_dll.log  -> the in-place vtable rewrite DOES
//       intercept Present of a swapchain created by a DIFFERENT
//       D3D11CreateDeviceAndSwapChain call. Mechanism validated.
//     · no "FIRST CALL"               -> the rewrite does not work even here,
//       and the real-game path cannot possibly work either.
//
//   IMPORTANT: this validates the HOOK MECHANISM only. It says nothing about
//   whether skin injection works in the game. Those are separate claims and
//   must not be conflated (this exact error was made twice before).
//
// BUILD (see build_d3d11_host.bat):
//   cl /MT /O2 /EHsc d3d11_host.cpp /link d3d11.lib dxgi.lib user32.lib gdi32.lib
//
// USAGE:
//   d3d11_host.exe <path-to-hid.dll> [frames] [outfile]
//   Prints one line per Present and writes a summary to outfile.

#include <Windows.h>
#include <d3d11.h>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
	if (m == WM_DESTROY) { ::PostQuitMessage(0); return 0; }
	return ::DefWindowProcW(h, m, w, l);
}

int wmain(int argc, wchar_t** argv)
{
	const wchar_t* dllPath{ argc > 1 ? argv[1] : L"..\\..\\artifacts\\proxy\\hid.dll" };
	const int frames{ argc > 2 ? _wtoi(argv[2]) : 240 };
	const wchar_t* outPath{ argc > 3 ? argv[3] : L"d3d11_host_result.txt" };

	FILE* out{ nullptr };
	::_wfopen_s(&out, outPath, L"w");

	const auto say = [&](const char* s) {
		std::printf("%s\n", s);
		if (out) { std::fprintf(out, "%s\n", s); std::fflush(out); }
	};

	say("=== d3d11_host: controlled Present-hook verification ===");

	// ---- window ----
	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = WndProc;
	wc.hInstance = ::GetModuleHandleW(nullptr);
	wc.lpszClassName = L"R3nzD3D11HostWnd";
	wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	::RegisterClassExW(&wc);

	const HWND hwnd{ ::CreateWindowExW(0, wc.lpszClassName, L"R3nz D3D11 Host",
		WS_OVERLAPPEDWINDOW, 100, 100, 900, 700, nullptr, nullptr, wc.hInstance, nullptr) };
	if (!hwnd) { say("FAIL: CreateWindowExW"); return 1; }
	::ShowWindow(hwnd, SW_SHOW);
	::UpdateWindow(hwnd);

	// ---- swapchain (mirrors the game: DX11 hardware, R8G8B8A8, no MSAA) ----
	DXGI_SWAP_CHAIN_DESC sd{};
	sd.BufferCount = 1;
	sd.BufferDesc.Width = 640;
	sd.BufferDesc.Height = 480;
	sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.OutputWindow = hwnd;
	sd.SampleDesc.Count = 1;
	sd.Windowed = TRUE;
	sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

	IDXGISwapChain* sc{ nullptr };
	ID3D11Device* dev{ nullptr };
	ID3D11DeviceContext* ctx{ nullptr };
	const HRESULT hr{ ::D3D11CreateDeviceAndSwapChain(
		nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
		D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx) };

	if (FAILED(hr) || !sc) {
		char buf[128];
		std::snprintf(buf, sizeof(buf), "FAIL: D3D11CreateDeviceAndSwapChain hr=0x%08lX", static_cast<unsigned long>(hr));
		say(buf);
		if (out) std::fclose(out);
		return 1;
	}
	say("OK: D3D11 swapchain created");

	// Record the vtable pointer of OUR swapchain, and its Present slot, so we
	// can tell later whether the payload DLL rewrote the SHARED vtable or only
	// swapped this instance's pointer.
	void** vmtBefore{ *reinterpret_cast<void***>(sc) };
	void* presentBefore{ vmtBefore[8] };

	char buf[256];
	std::snprintf(buf, sizeof(buf), "our swapchain=%p vtable=%p Present=%p",
		(void*)sc, (void*)vmtBefore, presentBefore);
	say(buf);

	// ---- render target so Present has real work ----
	ID3D11Texture2D* back{ nullptr };
	ID3D11RenderTargetView* rtv{ nullptr };
	if (SUCCEEDED(sc->GetBuffer(0, IID_PPV_ARGS(&back))) && back) {
		dev->CreateRenderTargetView(back, nullptr, &rtv);
		back->Release();
	}
	say(rtv ? "OK: render target view created" : "WARN: no render target view");

	// ---- load the proxy DLL; its payload thread installs the hook ----
	const HMODULE h{ ::LoadLibraryW(dllPath) };
	if (!h) {
		std::snprintf(buf, sizeof(buf), "FAIL: LoadLibraryW err=%lu", ::GetLastError());
		say(buf);
		if (out) std::fclose(out);
		return 1;
	}
	say("OK: proxy DLL loaded (payload thread now installs the hook)");

	// Give the payload thread time to reach self_hook::install_swapchain_hooks().
	// That function creates its own temp device/swapchain, which takes a moment.
	::Sleep(3000);

	// ---- did the SHARED vtable change? ----
	void** vmtAfter{ *reinterpret_cast<void***>(sc) };
	void* presentAfter{ vmtAfter[8] };

	std::snprintf(buf, sizeof(buf),
		"after load: vtable=%p Present=%p (vtable_changed=%s present_changed=%s)",
		(void*)vmtAfter, presentAfter,
		(vmtAfter != vmtBefore) ? "YES" : "no",
		(presentAfter != presentBefore) ? "YES" : "no");
	say(buf);

	if (presentAfter != presentBefore && vmtAfter == vmtBefore)
		say("VERDICT-STRUCT: shared vtable rewritten IN PLACE (expected for this fix)");
	else if (vmtAfter != vmtBefore)
		say("VERDICT-STRUCT: instance vtable pointer swapped (vmt_smart_hook style)");
	else
		say("VERDICT-STRUCT: vtable untouched - hook NOT installed");

	// ---- pump Present. If the hook works, startup code runs inside Present ----
	say("pumping Present...");
	for (int i = 0; i < frames; ++i) {
		if (rtv) {
			const float clear[4]{ 0.05f, 0.07f, 0.12f, 1.0f };
			ctx->ClearRenderTargetView(rtv, clear);
			ctx->OMSetRenderTargets(1, &rtv, nullptr);
		}
		sc->Present(0, 0);

		MSG msg{};
		while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
			::TranslateMessage(&msg);
			::DispatchMessageW(&msg);
		}
		::Sleep(16);
	}

	say("Present loop finished");

	if (rtv) rtv->Release();
	if (ctx) ctx->Release();
	if (dev) dev->Release();
	// deliberately not releasing sc: its vtable may be rewritten

	if (out) { std::fclose(out); }
	// Do not FreeLibrary: the payload thread must be allowed to die with the process.
	return 0;
}
