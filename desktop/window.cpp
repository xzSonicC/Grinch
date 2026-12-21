// Desktop window creation and Minecraft window discovery.
#include "desktop/desktop.h"
#include "core/util.h"

#include "imgui.h"

// imgui_impl_win32.h keeps this declaration inside '#if 0' (to avoid pulling
// <windows.h> from the header), so callers must forward-declare it themselves.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace grinch::desktop {

State g_state;

// ---------------------------------------------------------------- game window
struct FindCtx { HWND best = nullptr; DWORD pid = 0; };

static BOOL CALLBACK enumProc(HWND h, LPARAM lp) {
  FindCtx* ctx = (FindCtx*)lp;
  wchar_t cls[64];
  if (!GetClassNameW(h, cls, 64)) return TRUE;
  if (_wcsicmp(cls, L"GLFW30") != 0) return TRUE;
  wchar_t title[256];
  int n = GetWindowTextW(h, title, 256);
  if (n <= 0) return TRUE;
  // the Minecraft title looks like "Minecraft* 1.21.11" (other GLFW apps skip)
  for (int i = 0; i + 9 <= n; i++) {
    if (_wcsnicmp(title + i, L"Minecraft", 9) == 0) {
      if (!IsWindowVisible(h)) return TRUE;
      ctx->best = h;
      GetWindowThreadProcessId(h, &ctx->pid);
      return FALSE;
    }
  }
  return TRUE;
}

HWND findGameWindow(DWORD* pidOut) {
  FindCtx ctx;
  EnumWindows(enumProc, (LPARAM)&ctx);
  if (pidOut) *pidOut = ctx.pid;
  return ctx.best;
}

static BOOL CALLBACK enumAllProc(HWND h, LPARAM lp) {
  auto* out = (std::vector<GameInstance>*)lp;
  wchar_t cls[64];
  if (!GetClassNameW(h, cls, 64) || _wcsicmp(cls, L"GLFW30") != 0) return TRUE;
  wchar_t title[256];
  int n = GetWindowTextW(h, title, 256);
  if (n <= 0 || !IsWindowVisible(h)) return TRUE;
  for (int i = 0; i + 9 <= n; i++) {
    if (_wcsnicmp(title + i, L"Minecraft", 9) == 0) {
      GameInstance gi;
      gi.hwnd = h;
      gi.title.assign(title, title + n);
      GetWindowThreadProcessId(h, &gi.pid);
      out->push_back(std::move(gi));
      return TRUE; // keep enumerating: collect every instance
    }
  }
  return TRUE;
}

std::vector<GameInstance> findGameWindows() {
  std::vector<GameInstance> out;
  EnumWindows(enumAllProc, (LPARAM)&out);
  return out;
}

HWND findGameWindowPid(DWORD wantPid, DWORD* pidOut) {
  if (!wantPid) return findGameWindow(pidOut);
  for (auto& gi : findGameWindows())
    if (gi.pid == wantPid) { if (pidOut) *pidOut = gi.pid; return gi.hwnd; }
  if (pidOut) *pidOut = 0;
  return nullptr;
}

// ---------------------------------------------------------------- our window
static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp);

bool createDesktopWindow(const wchar_t* title, const wchar_t* className, bool show) {
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = wndProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = className;
  wc.hbrBackground = nullptr;
  RegisterClassExW(&wc);

  const DWORD style = WS_OVERLAPPEDWINDOW;
  const DWORD exStyle = WS_EX_TOOLWINDOW;
  RECT rect{0, 0, g_state.width, g_state.height};
  AdjustWindowRectEx(&rect, style, FALSE, exStyle);
  int width = rect.right - rect.left, height = rect.bottom - rect.top;
  int x = (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
  int y = (GetSystemMetrics(SM_CYSCREEN) - height) / 2;

  g_state.hwnd = CreateWindowExW(exStyle, className, title, style,
                                x, y, width, height, nullptr, nullptr, wc.hInstance, nullptr);
  if (!g_state.hwnd) return false;
  if (show) ShowWindow(g_state.hwnd, SW_SHOW);
  return true;
}

// ---------------------------------------------------------------- wndproc
static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_DESTROY:
      g_state.closing = true;
      PostQuitMessage(0);
      return 0;
    case WM_SIZE:
      if (wp != SIZE_MINIMIZED) {
        g_state.width = LOWORD(lp);
        g_state.height = HIWORD(lp);
      }
      break;
    case WM_SYSCOMMAND:
      if ((wp & 0xFFF0) == SC_KEYMENU) return 0; // no Alt-menu capture
      break;
  }
  ImGui_ImplWin32_WndProcHandler(h, msg, wp, lp);
  return DefWindowProcW(h, msg, wp, lp);
}

} // namespace grinch::desktop
