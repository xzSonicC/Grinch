// GRINCH in-process presenter. The Fabric callback and legacy window swap entry
// point use the same renderer with the game's OpenGL context current.
//   init-once (jvm + mc + imgui + wndproc subclass + client)
//   -> mc::frameBegin (JNI local frame) -> drain game-thread queue
//   -> ImGui NewFrame -> menu widgets -> client().frame (snapshot + behaviors + draw2D)
//   -> mc::frameEnd -> backdrop blur -> ImGui render -> original SwapBuffers.
#include "internal/internal.h"
#include "internal/blur.h"
#include "core/client.h"
#include "core/interop/mcapi.h"
#include "core/theme.h"
#ifndef GRINCH_FABRIC_STARTUP
#include "core/threads.h"
#include "MinHook.h"
#endif

#include <wingdi.h> // wglSwapBuffers (excluded by WIN32_LEAN_AND_MEAN)
#include <GL/gl.h>
#include "imgui.h"
#include "backends/imgui_impl_opengl3.h"
#include "backends/imgui_impl_win32.h"

namespace grinch::internal {

bool g_ready = false;
HWND g_hwnd = nullptr;

InternalGame& gameAdapter() {
  static InternalGame game;
  return game;
}

static int g_tries = 0;
static bool g_failed = false;
#ifdef GRINCH_FABRIC_STARTUP
static DWORD g_renderThread = 0;
static uint64_t g_initStarted = 0;
#endif

bool acceptsInput() {
#ifdef GRINCH_FABRIC_STARTUP
  return g_ready && GetCurrentThreadId() == g_renderThread;
#else
  return g_ready;
#endif
}

// ---------------------------------------------------------------- draw list bridge
// DrawList colors are 0xAARRGGBB; ImGui wants 0xAABBGGRR (theme::abgr converts).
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

// ---------------------------------------------------------------- init
static void ensureInit(HDC hdc) {
  if (g_ready || g_failed) return;
  ++g_tries;
#ifdef GRINCH_FABRIC_STARTUP
  if (!g_initStarted) g_initStarted = nowMs();
  const bool timedOut = nowMs() - g_initStarted > 15000;
#else
  const bool timedOut = g_tries > 1800;
  jvm::refreshClassLoader();
#endif
  if (timedOut) { g_failed = true; dlogf("internal: init gave up"); return; }
  if (!mc::init() || !mc::ready()) return; // game startup may still be in progress
  HWND hwnd = WindowFromDC(hdc);
  if (!hwnd) return;
#ifdef GRINCH_FABRIC_STARTUP
  g_renderThread = GetCurrentThreadId();
#endif
  g_hwnd = hwnd;

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  menu::applyTheme();
  const bool platformReady = ImGui_ImplWin32_Init(hwnd);
  const bool rendererReady = platformReady && ImGui_ImplOpenGL3_Init();
  if (!rendererReady || !installWndProc(hwnd)) {
    dlogf("internal: presenter initialization failed");
    if (rendererReady) ImGui_ImplOpenGL3_Shutdown();
    if (platformReady) ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g_hwnd = nullptr;
    g_failed = true;
    return;
  }

  client().init(&gameAdapter());
  client().setSnapshotProvider([](GameSnapshot& s) { mc::buildSnapshot(s); });
  client().onMenuToggled = [](bool open) {
    mc::setMouseGrabbed(!open);
#ifdef GRINCH_FABRIC_STARTUP
    dlogf("fabric: menu %s", open ? "opened" : "closed");
#endif
  };
  client().menuBackdropControl = true;

#ifndef GRINCH_FABRIC_STARTUP
  client().shutdownAvailable = true;
#endif

  g_ready = true;
  dlogf("internal: ready after %d frames (hwnd=%p)", g_tries, hwnd);
}

// Minecraft's texture uploads set GL_UNPACK_SKIP_PIXELS/ROWS/ALIGNMENT and leave
// them set; the ImGui backend only resets ROW_LENGTH before uploading the font
// atlas. Inheriting a nonzero skip uploads the atlas shifted: scrambled glyphs
// and filled rects sampling the wrong "white" texel (invisible panels). Reset to
// GL defaults for our frame and give the game its values back afterwards.
struct UnpackStateGuard {
  static constexpr GLenum kIds[] = { GL_UNPACK_SWAP_BYTES, GL_UNPACK_LSB_FIRST, GL_UNPACK_ROW_LENGTH,
                                     GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS, GL_UNPACK_ALIGNMENT,
                                     0x806E /* IMAGE_HEIGHT */, 0x806D /* SKIP_IMAGES */ };
  static constexpr GLint kDefaults[] = { 0, 0, 0, 0, 0, 4, 0, 0 };
  GLint saved[8];
  UnpackStateGuard() {
    for (int i = 0; i < 8; i++) { glGetIntegerv(kIds[i], &saved[i]); glPixelStorei(kIds[i], kDefaults[i]); }
  }
  ~UnpackStateGuard() { for (int i = 0; i < 8; i++) glPixelStorei(kIds[i], saved[i]); }
};

void stopPresentation() {
  g_failed = true;
  if (!g_ready) return;
  g_ready = false;
  uninstallWndProc(g_hwnd);
#ifndef GRINCH_FABRIC_STARTUP
  if (client().menuOpen.exchange(false)) mc::setMouseGrabbed(true);
#else
  client().setMenuOpen(false);
#endif
  mc::setActivityObserver(false);
  client().shutdown();
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplWin32_Shutdown();
  ImGui::DestroyContext();
  g_hwnd = nullptr;
  dlogf("internal: presenter stopped");
}

PresentStatus presentFrame(HDC hdc) {
  if (g_failed) return PresentStatus::Failed;
  if (!hdc || !jvm::init() || !mc::frameBegin()) return PresentStatus::Waiting;
  struct FrameRefs {
    ~FrameRefs() { mc::frameEnd(); }
  } refs;
  ensureInit(hdc);
  if (!g_ready) return g_failed ? PresentStatus::Failed : PresentStatus::Waiting;

  UnpackStateGuard unpack;
  runGameThreadQueue();
  ImGui_ImplOpenGL3_NewFrame();
  ImGui_ImplWin32_NewFrame();
  ImGui::NewFrame();
  menu::render();
  DrawList dl = makeDrawList();
  ImVec2 display = ImGui::GetIO().DisplaySize;
  client().frame(dl, static_cast<int>(display.x), static_cast<int>(display.y));
  ImGui::Render();

#ifndef GRINCH_FABRIC_STARTUP
  if (client().shutdownRequested.load()) {
    stopPresentation();
    return PresentStatus::Failed;
  }
#endif
  float backdrop = menu::backdropAlpha();
  Module* opts = client().mm().byId("options");
  std::string bg = opts ? opts->enumVal("options-menu-background") : "Black";
  if (backdrop > 0.01f && bg != "See Through") {
    RECT rc;
    if (GetClientRect(g_hwnd, &rc) && rc.right > 0 && rc.bottom > 0) {
      blur::ensure(rc.right, rc.bottom);
      if (bg == "Blur") blur::drawBackdrop(0.18f, backdrop, (int)opts->fval("options-menu-blur"));
      else blur::drawBackdrop(1.f, backdrop, 1);
    }
  }
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
  return PresentStatus::Ready;
}

#ifndef GRINCH_FABRIC_STARTUP
typedef BOOL(WINAPI* fnSwapBuffers)(HDC);
static fnSwapBuffers oSwapBuffers = nullptr;

static BOOL WINAPI hkSwapBuffers(HDC hdc) {
  grinch::tlsEnsureCurrentThread(false, DLL_THREAD_ATTACH);
  presentFrame(hdc);
  return oSwapBuffers(hdc);
}

// ---------------------------------------------------------------- install
bool installSwapHook() {
  HMODULE gl = GetModuleHandleA("opengl32.dll");
  if (!gl) return false;
  void* target = (void*)GetProcAddress(gl, "wglSwapBuffers");
  if (!target) return false;
  MH_STATUS s = MH_Initialize();
  if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED) return false;
  if (MH_CreateHook(target, (void*)&hkSwapBuffers, (void**)&oSwapBuffers) != MH_OK) return false;
  if (MH_EnableHook(target) != MH_OK) return false;
  dlogf("internal: wglSwapBuffers hooked");
  return true;
}
#endif

} // namespace grinch::internal
