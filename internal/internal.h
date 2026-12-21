// GRINCH internal mode: shared state for the in-process DLL.
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace grinch { class InternalGame; }

namespace grinch::internal {
extern bool g_ready;   // full init (jvm + mc + imgui + window hook) done
extern HWND g_hwnd;    // game window

// internal/wndproc.cpp
bool installWndProc(HWND hwnd);
void uninstallWndProc(HWND hwnd);
// internal/gl_hook.cpp
enum class PresentStatus : int { Failed = -1, Waiting = 0, Ready = 1 };
PresentStatus presentFrame(HDC hdc);
InternalGame& gameAdapter();
bool acceptsInput();
void stopPresentation();
bool installSwapHook();
// internal/menu.cpp
namespace menu {
void applyTheme();
void render();          // between ImGui::NewFrame and ImGui::Render
float backdropAlpha();  // blur/dim intensity for the current fade animation
}
}
