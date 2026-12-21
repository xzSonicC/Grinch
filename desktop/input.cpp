// Hotkeys and module mouse events for the external client.
#include "desktop/desktop.h"
#include "core/client.h"
#include "core/keys.h"

namespace grinch::desktop {

static HHOOK g_kbHook = nullptr;
static HHOOK g_msHook = nullptr;

static bool isGameFocused(HWND foreground) {
  const HWND game = g_state.gameHwnd.load();
  return foreground && game && (foreground == game || GetAncestor(foreground, GA_ROOT) == game);
}

static LRESULT CALLBACK kbHook(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION && g_state.hwnd) {
    KBDLLHOOKSTRUCT* k = (KBDLLHOOKSTRUCT*)lp;
    if (!(k->flags & LLKHF_INJECTED)) {
      bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
      LPARAM fake = (LPARAM)1 | ((LPARAM)k->scanCode << 16) |
                   ((k->flags & LLKHF_EXTENDED) ? (1LL << 24) : 0);
      int glfwKey = keys::vkToGlfw(k->vkCode, fake);

      const HWND foreground = GetForegroundWindow();
      const bool gameFocused = isGameFocused(foreground);
      if (glfwKey && (gameFocused || foreground == g_state.hwnd)) {
        client().handleKey(glfwKey, down, gameFocused);
      }

      // the menu key itself should never reach the game
      if (glfwKey && glfwKey == client().menuKey && gameFocused) return 1;
    }
  }
  return CallNextHookEx(g_kbHook, code, wp, lp);
}

static LRESULT CALLBACK msHook(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION && g_state.hwnd && isGameFocused(GetForegroundWindow())) {
    bool down;
    int button = -1;
    switch (wp) {
      case WM_LBUTTONDOWN: down = true; button = 0; break;
      case WM_LBUTTONUP:   down = false; button = 0; break;
      case WM_RBUTTONDOWN: down = true; button = 1; break;
      case WM_RBUTTONUP:   down = false; button = 1; break;
      case WM_MBUTTONDOWN: down = true; button = 2; break;
      case WM_MBUTTONUP:   down = false; button = 2; break;
      default: down = false; break;
    }
    if (button >= 0) {
      bool pass = client().handleMouseButton(button, down);
      // a module swallowed this press (swap-hit, anti-action): like the internal
      // WndProc, the game never sees the down (the up passes; a lone up is harmless).
      if (!pass && down && !client().gameplayPaused() && isGameFocused(GetForegroundWindow())) return 1;
    }
  }
  return CallNextHookEx(g_msHook, code, wp, lp);
}

bool installInputHooks() {
  g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, kbHook, GetModuleHandleW(nullptr), 0);
  g_msHook = SetWindowsHookExW(WH_MOUSE_LL, msHook, GetModuleHandleW(nullptr), 0);
  return g_kbHook != nullptr;
}

void removeInputHooks() {
  if (g_kbHook) { UnhookWindowsHookEx(g_kbHook); g_kbHook = nullptr; }
  if (g_msHook) { UnhookWindowsHookEx(g_msHook); g_msHook = nullptr; }
}

} // namespace grinch::desktop
