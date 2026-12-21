// Standalone window for the external client.
#include "desktop/desktop.h"
#include "core/client.h"
#include "core/branding.h"
#include "core/external/ExternalGame.h"
#include "core/theme.h"
#include "core/util.h"

#include "imgui.h"
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"

#include <shellapi.h>
#include <cwctype>


// internal/menu.cpp is compiled into this target too (it is GL-free)
namespace grinch::internal::menu {
void applyTheme();
void render();
float backdropAlpha();
}

namespace grinch::desktop {

// DrawList bridge (same shape as gl_hook.cpp's makeDrawList; DX11 backend).
static DrawList makeDrawList() {
  DrawList dl;
  ImDrawList* bg = ImGui::GetBackgroundDrawList();
  dl.triangleFilled = [bg](Vec2 a, Vec2 b, Vec2 c, uint32_t color) {
    bg->AddTriangleFilled({a.x, a.y}, {b.x, b.y}, {c.x, c.y}, theme::abgr(color));
  };
  dl.line = [bg](Vec2 a, Vec2 b, uint32_t c, float th) {
    bg->AddLine({ a.x, a.y }, { b.x, b.y }, theme::abgr(c), th);
  };
  dl.rectFilled = [bg](Vec2 tl, Vec2 br, uint32_t c, float r) {
    bg->AddRectFilled({ tl.x, tl.y }, { br.x, br.y }, theme::abgr(c), r);
  };
  dl.rectOutline = [bg](Vec2 tl, Vec2 br, uint32_t c, float th, float r) {
    bg->AddRect({ tl.x, tl.y }, { br.x, br.y }, theme::abgr(c), r, 0, th);
  };
  dl.circle = [bg](Vec2 ct, float rad, uint32_t c, int seg, float th) {
    bg->AddCircle({ ct.x, ct.y }, rad, theme::abgr(c), seg, th);
  };
  dl.circleFilled = [bg](Vec2 ct, float rad, uint32_t c, uint32_t lc, int seg) {
    bg->AddCircleFilled({ ct.x, ct.y }, rad, theme::abgr(c), seg);
    if (lc) bg->AddCircle({ ct.x, ct.y }, rad, theme::abgr(lc), seg, 1.f);
  };
  dl.text = [bg](Vec2 pos, const std::string& t, uint32_t c, float size) {
    bg->AddText(ImGui::GetFont(), size, { pos.x, pos.y }, theme::abgr(c), t.c_str());
  };
  dl.textSize = [](const std::string& t, float size) {
    ImVec2 s = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, -1.f, t.c_str());
    return Vec2(s.x, s.y);
  };
  dl.bezier = [bg](Vec2 a, Vec2 c, Vec2 b, uint32_t col, float th) {
    bg->AddBezierCubic({ a.x, a.y }, { c.x, c.y }, { c.x, c.y }, { b.x, b.y }, theme::abgr(col), th);
  };
  return dl;
}

// True when we were spawned from a random-named copy in %TEMP% (loader path).
static bool runningFromTemp() {
  wchar_t path[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (!n || n >= MAX_PATH) return false;
  std::wstring self(path, n);
  std::wstring base = self.substr(self.find_last_of(L"\\/") + 1);
  if (base.size() != 18 || _wcsicmp(base.c_str() + 14, L".exe") != 0) return false;
  for (int i = 0; i < 14; i++)
    if (!iswxdigit(base[i])) return false;
  wchar_t tmp[MAX_PATH];
  if (!GetTempPathW(MAX_PATH, tmp)) return false;
  return _wcsnicmp(self.c_str(), tmp, wcslen(tmp)) == 0;
}

static void scheduleSelfDeleteIfTemp() {
  if (!runningFromTemp()) return;
  wchar_t path[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (n && n < MAX_PATH) spawnDeleteWhenExit(GetCurrentProcessId(), std::wstring(path, n));
}

static void parseArgs(PWSTR cmd, int& agentPort) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(cmd, &argc);
  if (!argv) return;
  for (int i = 0; i < argc; i++) {
    if (!_wcsicmp(argv[i], L"--agent") && i + 1 < argc) agentPort = _wtoi(argv[++i]);
    else if (!_wcsicmp(argv[i], L"--pid") && i + 1 < argc) g_state.wantPid = (DWORD)_wtoi(argv[++i]);
  }
  LocalFree(argv);
}

static int run(int agentPort) {
  g_state.width = 1280;
  g_state.height = 720;

  // erase our temp copy whenever we end -- normal exit, crash, or killed: the
  // waiter watches our pid, so the .exe can never be left behind in %TEMP%
  scheduleSelfDeleteIfTemp();

  if (!createDesktopWindow(branding::loaderTitle)) {
    dlogf("external: window creation failed (gle=%lu)", GetLastError());
    return 1;
  }
  if (!dxInit()) {
    dlogf("external: dx11 init failed");
    return 1;
  }

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  internal::menu::applyTheme();
  ImGui_ImplWin32_Init(g_state.hwnd);
  ImGui_ImplDX11_Init(g_dx.device, g_dx.ctx);

  static ext::ExternalGame game;
  int bound = game.startListen(agentPort);
  dlogf("external: engine listening on %d", bound);

  client().init(&game);
  // The external settings window can stay open while the game has focus.
  client().setMenuGatesGameplay(false);
  client().shutdownAvailable = true;
  client().setSnapshotProvider([&](GameSnapshot& s) {
    game.copySnapshot(s);
    // Render the HUD in the external window.
    RECT rc;
    if (GetClientRect(g_state.hwnd, &rc) && rc.right > 0 && rc.bottom > 0) {
      s.windowW = rc.right;
      s.windowH = rc.bottom;
    }
    const HWND foreground = GetForegroundWindow();
    s.windowFocused = foreground && (foreground == g_state.hwnd || foreground == g_state.gameHwnd.load());
  });
  installInputHooks();
  if (bound) startAttachThread(bound);

  client().setMenuOpen(true);

  // ---- frame loop (render thread)
  while (!g_state.closing) {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT) g_state.closing = true;
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    if (client().shutdownRequested.load()) g_state.closing = true;

    if (g_dx.width != g_state.width || g_dx.height != g_state.height) {
      g_dx.width = g_state.width;
      g_dx.height = g_state.height;
      dxResize();
    }

    game.runTasks();
    dxBeginFrame();

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    internal::menu::render();

    DrawList dl = makeDrawList();
    client().frame(dl);

    const std::wstring status = g_state.status.load();
    int length = (int)status.size();
    int bytes = WideCharToMultiByte(CP_UTF8, 0, status.data(), length, nullptr, 0, nullptr, nullptr);
    std::string label(bytes, 0);
    if (bytes > 0) {
      WideCharToMultiByte(CP_UTF8, 0, status.data(), length, label.data(), bytes, nullptr, nullptr);
      ImGui::GetBackgroundDrawList()->AddText(
          { (float)g_dx.width - 12.f - ImGui::CalcTextSize(label.c_str()).x, 10.f },
          IM_COL32(154, 150, 160, 200), label.c_str());
    }

    // Dim the external window behind the menu.
    float backdrop = internal::menu::backdropAlpha();
    if (backdrop > 0.01f)
      ImGui::GetBackgroundDrawList()->AddRectFilled(
          { 0, 0 }, { (float)g_dx.width, (float)g_dx.height },
          IM_COL32(8, 8, 10, (int)(150 * backdrop)));

    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    dxEndFrame();
  }

  removeInputHooks();
  client().shutdown();
  game.stop();


  ImGui_ImplDX11_Shutdown();
  ImGui_ImplWin32_Shutdown();
  ImGui::DestroyContext();
  return 0;
}

} // namespace grinch::desktop

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdLine, int) {
  using namespace grinch::desktop;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
  int agentPort = 7866;
  parseArgs(cmdLine, agentPort);
  return run(agentPort);
}
