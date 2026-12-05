// imconfig.h -- ImGui build configuration for R3nzSkin
//
// WHY THIS FILE EXISTS
//   ImGui ships no imconfig.h by default; defining IMGUI_USER_CONFIG is the
//   supported way to override its compile-time behaviour.
//
//   Two things must be overridden for use inside a game process:
//
//   1. IM_ASSERT
//      Default is <assert.h>'s assert(). In a game process a failed assertion
//      either pops a CRT dialog (blocking the render thread) or terminates the
//      host outright. That is not acceptable for an in-process hook: an ImGui
//      bookkeeping mistake must never kill the game.
//
//      This actually happened: a missing ImGui::EndTabBar() left the tab-bar
//      window on the ID stack, and the resulting
//      "SizeOfIDStack == window->IDStack.Size" assertion (imgui.cpp:7379)
//      stopped the process.
//
//      Assertions are routed to the project heartbeat log instead, so the
//      failure stays observable without ending the host.
//
//   2. IMGUI_DISABLE_OBSOLETE_FUNCTIONS
//      Keeps the API surface small; this codebase uses none of them.
//
// NOTE: the assertion handler is deliberately NOT re-entrant into ImGui and
// uses no CRT allocation -- it may fire in any thread, including inside
// present/draw callbacks.

#pragma once

#include <Windows.h>

// Heartbeat logger (CreateFileW/WriteFile only: safe under loader lock,
// safe inside a render callback, allocates nothing).
#include "heartbeat.hpp"

namespace imgui_assert_impl {

// Format a very small integer without touching the CRT.
inline void append_uint(char* buf, int& len, unsigned v, int cap) noexcept
{
	char tmp[16]{};
	int  k{ 0 };
	if (v == 0) tmp[k++] = '0';
	while (v) { tmp[k++] = static_cast<char>('0' + (v % 10u)); v /= 10u; }
	while (k > 0 && len < cap) buf[len++] = tmp[--k];
}

inline void on_assert(const char* expr, const char* file, int line) noexcept
{
	char buf[256]{};
	int  len{ 0 };
	const auto put = [&](const char* s) noexcept {
		while (s && *s && len < static_cast<int>(sizeof(buf)) - 1) buf[len++] = *s++;
	};

	put("IM_ASSERT failed: ");
	put(expr ? expr : "(null)");
	put("  @ ");
	put(file ? file : "?");
	put(":");
	append_uint(buf, len, static_cast<unsigned>(line), static_cast<int>(sizeof(buf)) - 1);
	buf[len] = 0;

	r3nz_hb::log(buf);
}

} // namespace imgui_assert_impl

// Log instead of terminate.
#define IM_ASSERT(_EXPR)                                                       \
	do {                                                                       \
		if (!(_EXPR))                                                          \
			::imgui_assert_impl::on_assert(#_EXPR, __FILE__, __LINE__);        \
	} while (0)

// Not used by this codebase; smaller surface, fewer accidental dependencies.
#define IMGUI_DISABLE_OBSOLETE_FUNCTIONS
