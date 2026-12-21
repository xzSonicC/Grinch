// GRINCH internal input: subclasses the GLFW window's WndProc.
//   menu closed -> everything flows to the game; we just track key/mouse state.
//   menu open   -> messages go to ImGui and are swallowed (the game never sees them).
#include "internal/internal.h"
#include "core/client.h"
#include "core/keys.h"
#include "imgui.h"
#include "backends/imgui_impl_win32.h"

// imgui_impl_win32.h keeps this declaration inside '#if 0' (to avoid pulling
// <windows.h> from the header), so callers must forward-declare it themselves.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace grinch::internal {

static WNDPROC g_origProc = nullptr;

static LRESULT CALLBACK grinchWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  if (g_origProc && acceptsInput()) {
    // track key state for modules + menu/hotkeys (fresh presses only reach Client)
    switch (msg) {
      case WM_KEYDOWN: case WM_SYSKEYDOWN: {
        int k = keys::vkToGlfw(wp, lp);
        // menu open == typing into ImGui (it's modal over the one game window),
        // so binds only fire while the menu is closed.
        if (k) client().handleKey(k, true, !client().menuOpen.load());
        break;
      }
      case WM_KEYUP: case WM_SYSKEYUP: {
        int k = keys::vkToGlfw(wp, lp);
        if (k) client().handleKey(k, false, !client().menuOpen.load());
        break;
      }
      case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        if (!client().handleMouseButton(0, true)) return 0; break;
      case WM_LBUTTONUP: client().handleMouseButton(0, false); break;
      case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
        if (!client().handleMouseButton(1, true)) return 0; break;
      case WM_RBUTTONUP: client().handleMouseButton(1, false); break;
      case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK:
        if (!client().handleMouseButton(2, true)) return 0; break;
      case WM_MBUTTONUP: client().handleMouseButton(2, false); break;
    }

    if (client().menuOpen.load()) {
      // ImGui consumes input while the menu is open; the game must not see it.
      ImGui_ImplWin32_WndProcHandler(h, msg, wp, lp);
      switch (msg) {
        case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
        case WM_CHAR: case WM_SYSCHAR: case WM_UNICHAR:
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN: case WM_XBUTTONUP:
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
          return 0; // swallowed
        default: break; // size/paint/activation still reach the game
      }
    }
  }
  return CallWindowProcW(g_origProc, h, msg, wp, lp);
}

bool installWndProc(HWND hwnd) {
  if (!hwnd || g_origProc) return g_origProc != nullptr;
  g_origProc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)grinchWndProc);
  return g_origProc != nullptr;
}

void uninstallWndProc(HWND hwnd) {
  if (hwnd && g_origProc && (WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == grinchWndProc)
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)g_origProc);
}

} // namespace grinch::internal
