// Grinch launcher for the internal client and standalone external window.
#include "loader/ui.h"
#include "loader/inject.h"
#include "loader/payload.h"
#include "desktop/desktop.h"
#include "core/branding.h"
#include "core/util.h"

#include "imgui.h"
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"

#include <thread>

namespace grinch::loader {

using desktop::g_state;
using desktop::g_dx;

static std::thread g_worker;

static void spawnExternal(const std::vector<uint8_t>& exe, DWORD pid) {
  std::wstring path = dropToTemp(exe, L".exe");
  if (path.empty()) throw std::runtime_error("could not write the external client");

  std::wstring cmd = L"\"" + path + L"\"";
  if (pid) cmd += L" --pid " + std::to_wstring(pid); // target the chosen instance

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(0);
  BOOL ok = CreateProcessW(path.c_str(), buf.data(), nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi);
  if (!ok) {
    DeleteFileW(path.c_str()); // never leave a dropped exe behind
    throw std::runtime_error("could not start the external client");
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
}

static void runWork(Mode mode) {
  dlogf("loader: work started (mode %d)", (int)mode);
  try {
    // the UI picker chose the target process; fall back to auto-detect if unset
    g_ui.setStatus("looking for the game...");
    DWORD pid = g_ui.targetPid.load();
    if (pid) {
      // confirm the chosen instance still has a live window
      HWND gw = desktop::findGameWindowPid(pid, nullptr);
      if (!gw) { pid = 0; }
    }
    if (!pid) {
      HWND gw = nullptr;
      for (int i = 0; i < 50 && !gw; i++) { gw = desktop::findGameWindow(&pid); if (!gw) Sleep(200); }
      if (!gw) throw std::runtime_error("no running Minecraft found (start the game first)");
    }

    if (mode == Mode::Internal) {
      g_ui.setStatus("mapping the client into the game...");
      std::vector<uint8_t> dll = loadPayload(RES_DLL);
      if (dll.empty()) throw std::runtime_error("payload missing -- rebuild the loader");
      InjectResult r = injectDll(pid, dll.data(), dll.size());
      if (!r.ok) throw std::runtime_error(r.error);
      g_ui.setStatus("injected. open the menu with Right Shift.");
    } else {
      g_ui.setStatus("starting the engine...");
      std::vector<uint8_t> exe = loadPayload(RES_EXTERNAL);
      if (exe.empty()) throw std::runtime_error("payload missing -- rebuild the loader");
      spawnExternal(exe, pid);
      g_ui.setStatus("external client started.");
    }

    g_ui.successAtMs = nowMs();
    g_ui.phase = Phase::Success;
  } catch (const std::exception& e) {
    dlogf("loader: work failed: %s", e.what());
    g_ui.setStatus(e.what());
    g_ui.phase = Phase::Failed;
  }
}

static int run() {
  g_state.width = 500;
  g_state.height = 565;
  if (!desktop::createDesktopWindow(branding::loaderTitle, L"GRINCHLoader", false)) {
    dlogf("loader: window creation failed (gle=%lu)", GetLastError());
    return 1;
  }
  // fixed size, centered on the primary screen, always on top (the freshly
  // spawned engine window is not -- the loader's success screen must stay
  // visible above it for its last moment)
  {
    LONG_PTR st = GetWindowLongPtrW(g_state.hwnd, GWL_STYLE);
    st &= ~(WS_SIZEBOX | WS_MAXIMIZEBOX);
    SetWindowLongPtrW(g_state.hwnd, GWL_STYLE, st);
    RECT wr, dr;
    GetWindowRect(g_state.hwnd, &wr);
    GetClientRect(GetDesktopWindow(), &dr);
    int x = (dr.right - (wr.right - wr.left)) / 2;
    int y = (dr.bottom - (wr.bottom - wr.top)) / 2;
    SetWindowPos(g_state.hwnd, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
  }

  // The opaque launcher presents directly to its own window.
  if (!desktop::dxInit()) {
    dlogf("loader: dx11 init failed");
    return 1;
  }

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  uiInitFonts(); // fonts must exist before the backend builds the atlas
  ImGui_ImplWin32_Init(g_state.hwnd);
  ImGui_ImplDX11_Init(g_dx.device, g_dx.ctx);

  ShowWindow(g_state.hwnd, SW_SHOW);

  while (!g_state.closing) {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT) g_state.closing = true;
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }

    if (g_dx.width != g_state.width || g_dx.height != g_state.height) {
      g_dx.width = g_state.width;
      g_dx.height = g_state.height;
      desktop::dxResize();
    }

    desktop::dxBeginFrame();
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    uiRender();
    if (g_ui.startRequested) {
      g_ui.startRequested = false;
      if (g_worker.joinable()) g_worker.join();
      g_worker = std::thread(runWork, g_ui.mode);
    }
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    desktop::dxEndFrame();

    if (g_ui.requestQuit) {
      DestroyWindow(g_state.hwnd);
      g_state.closing = true;
    }
  }

  if (g_worker.joinable()) g_worker.join();
  ImGui_ImplDX11_Shutdown();
  ImGui_ImplWin32_Shutdown();
  ImGui::DestroyContext();
  return 0;
}

} // namespace grinch::loader

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  using namespace grinch::loader;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  // single instance
  HANDLE mtx = CreateMutexW(nullptr, TRUE, L"Local\\GRINCH-Loader");
  if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) return 0;

  int rc = run();
  if (mtx) {
    ReleaseMutex(mtx);
    CloseHandle(mtx);
  }
  return rc;
}
