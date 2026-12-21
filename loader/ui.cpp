// See ui.h. Everything is drawn by hand on the background draw list: dark
// glass, green accent gradient, rounded cards, glow + sweep animations.
#include "loader/ui.h"
#include "core/branding.h"
#include "core/theme.h"
#include "core/theme_ui.h"
#include "core/util.h"
#include "desktop/desktop.h" // findGameWindows (process picker)

#include "imgui.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace grinch::loader {

UiState g_ui;

static ImFont* s_fMain = nullptr;
static ImFont* s_fBold = nullptr;
static ImFont* s_fSmall = nullptr;
static constexpr uint32_t kBackground = 0xFF0B160E;
static constexpr uint32_t kCard = 0xFF14261A;
static constexpr uint32_t kCardHover = 0xFF20382A;
static constexpr uint32_t kGreen = 0xFF48C46A;
static constexpr uint32_t kLime = 0xFF8FE85A;
static constexpr uint32_t kButtonStart = 0xFF17572F;
static constexpr uint32_t kButtonEnd = 0xFF24743D;

static ImU32 imc(uint32_t argb) { return theme::abgr(argb); }

static constexpr uint32_t tinted(uint32_t color, uint32_t alpha) {
  return (color & 0x00FFFFFFu) | (alpha << 24);
}

void uiInitFonts() {
  theme::Fonts f = theme::applyImGui();
  s_fMain = f.main;
  s_fBold = f.bold;
  s_fSmall = f.small;
  ImGui::GetStyle().Colors[ImGuiCol_NavCursor] = ImGui::ColorConvertU32ToFloat4(imc(kLime));
}

static void drawWordmark(ImDrawList& draw, ImVec2 pos, float size, bool centered = false) {
  constexpr auto& word = branding::name;
  constexpr int letters = sizeof(word) - 1;
  float widths[letters];
  float total = 0.f;
  for (int i = 0; i < letters; ++i) {
    widths[i] = s_fBold->CalcTextSizeA(size, FLT_MAX, 0.f, word + i, word + i + 1).x;
    total += widths[i];
  }
  if (centered) pos.x -= total * .5f;
  const ImVec4 start = ImGui::ColorConvertU32ToFloat4(imc(kGreen));
  const ImVec4 end = ImGui::ColorConvertU32ToFloat4(imc(kLime));
  for (int i = 0; i < letters; ++i) {
    const float t = float(i) / (letters - 1);
    const ImVec4 color(start.x + (end.x - start.x) * t, start.y + (end.y - start.y) * t,
                       start.z + (end.z - start.z) * t, 1.f);
    draw.AddText(s_fBold, size, pos, ImGui::ColorConvertFloat4ToU32(color), word + i, word + i + 1);
    pos.x += widths[i];
  }
}

struct CardInfo { const char* name; const char* desc; };

static const CardInfo kCards[2] = {
  { "Internal", "injected into the game\nmenu key: Right Shift" },
  { "External", "standalone window\nmenu key: Right Shift" },
};

void uiRender() {
  ImGuiIO& io = ImGui::GetIO();
  const std::string statusLine = g_ui.statusText();

  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  const ImVec2 ws = io.DisplaySize;
  const float t = (float)ImGui::GetTime();
  dl->PushClipRect({ 0, 0 }, ws, true);

  // Host the interactive widgets (card / inject InvisibleButtons) in a fullscreen,
  // chromeless, transparent window -- otherwise ImGui drops them into its default
  // "Debug" window, whose title bar then sits on top of the loader.
  ImGui::SetNextWindowPos({ 0, 0 });
  ImGui::SetNextWindowSize(ws);
  ImGui::Begin("##loader", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
               ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
               ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus);

  // ---- backdrop: deep base + two slowly drifting accent orbs
  dl->AddRectFilled({ 0, 0 }, ws, imc(kBackground), 0.f);
  float ox = ws.x * (0.5f + 0.28f * sinf(t * 0.21f));
  float oy = ws.y * (0.30f + 0.10f * cosf(t * 0.17f));
  dl->AddCircleFilled({ ox, oy }, ws.x * 0.55f, imc(tinted(kGreen, 0x14)), 48);
  dl->AddCircleFilled({ ox, oy }, ws.x * 0.34f, imc(tinted(kLime, 0x12)), 48);
  float ox2 = ws.x * (0.5f - 0.30f * sinf(t * 0.13f + 2.f));
  float oy2 = ws.y * (0.88f + 0.06f * sinf(t * 0.19f));
  dl->AddCircleFilled({ ox2, oy2 }, ws.x * 0.42f, imc(tinted(kLime, 0x0E)), 48);
  dl->AddRectFilled({ 0, 0 }, ws, imc(tinted(kBackground, 0x66)), 0.f); // veil so the orbs stay soft

  const float pad = 30.f;
  const Phase ph = g_ui.phase.load();

  // ===================== loading screen (Working / Success) =====================
  if (ph == Phase::Working || ph == Phase::Success) {
    float cx = ws.x * 0.5f, cy = ws.y * 0.42f;
    const float lsz = 46.f;
    drawWordmark(*dl, {cx, cy - lsz * .6f}, lsz, true);
    const char* tag = ph == Phase::Success ? "ready"
                    : (g_ui.mode == Mode::Internal ? "injecting into the game" : "starting the external client");
    float tgw = s_fSmall->CalcTextSizeA(14.f, FLT_MAX, 0.f, tag).x;
    dl->AddText(s_fSmall, 14.f, { cx - tgw * 0.5f, cy - lsz * 0.6f + lsz + 12.f }, imc(theme::TEXT_DIM), tag);
    // progress bar: eases toward 90% while working, snaps to full on success
    float barW = ws.x * 0.52f, barH = 7.f;
    float bx = cx - barW * 0.5f, byy = cy + 66.f;
    dl->AddRectFilled({ bx, byy }, { bx + barW, byy + barH }, imc(0x24FFFFFF), barH * 0.5f);
    uint64_t sms = g_ui.workStartMs.load();
    float el = sms ? (float)(nowMs() - sms) : 0.f;
    float prog = ph == Phase::Success ? 1.f : std::min(0.9f, el / 1100.f);
    float fillW = std::max(barH, barW * prog);
    dl->AddRectFilled({ bx, byy }, { bx + fillW, byy + barH }, imc(kGreen), barH * 0.5f);
    dl->AddRectFilled({ bx + fillW - 12.f, byy - 2.f }, { bx + fillW + 2.f, byy + barH + 2.f }, imc(tinted(kLime, 0x50)), barH);
    if (!statusLine.empty()) {
      int dots = ph == Phase::Working ? (int)(t * 2.f) % 4 : 0;
      char sbuf[256]; snprintf(sbuf, sizeof(sbuf), "%s%.*s", statusLine.c_str(), dots, "...");
      float sw = s_fSmall->CalcTextSizeA(13.f, FLT_MAX, 0.f, sbuf).x;
      dl->AddText(s_fSmall, 13.f, { cx - sw * 0.5f, byy + 22.f }, imc(0x909A96A0), sbuf);
    }
    if (ph == Phase::Success && nowMs() - g_ui.successAtMs > 1400) g_ui.requestQuit = true;
  } else {
  // ---- title
  {
    float y = pad + 4.f;
    drawWordmark(*dl, {pad, y}, 34.f);
    dl->AddText(s_fSmall, 14.f, { pad, y + 42.f }, imc(theme::TEXT_DIM),
               "utility client  ·  minecraft 1.21.11  ·  single player");
  }

  // ---- mode cards
  struct CardRect { ImVec2 tl, br; } rects[IM_ARRAYSIZE(kCards)];
  {
    const float gap = 12.f;
    const float cw = (ws.x - pad * 2.f - gap) * 0.5f;
    const float ch = 92.f;
    float top = pad + 92.f;
    for (int i = 0; i < IM_ARRAYSIZE(kCards); i++) {
      ImVec2 tl = { pad + i * (cw + gap), top };
      rects[i] = { tl, { tl.x + cw, tl.y + ch } };
    }

    for (int i = 0; i < IM_ARRAYSIZE(kCards); i++) {
      bool selected = (int)g_ui.mode == i;
      bool hovered = ImGui::IsMouseHoveringRect(rects[i].tl, rects[i].br);
      ImGui::SetCursorScreenPos(rects[i].tl);
      ImGui::PushID(i);
      if (ImGui::InvisibleButton("card", { rects[i].br.x - rects[i].tl.x, rects[i].br.y - rects[i].tl.y }))
        g_ui.mode = (Mode)i;
      ImGui::PopID();

      // body
      float hoverT = hovered ? 1.f : 0.f;
      dl->AddRectFilled(rects[i].tl, rects[i].br, imc(hoverT ? kCardHover : kCard), 14.f);
      // left accent edge when selected
      if (selected) {
        dl->AddRectFilledMultiColor(rects[i].tl, { rects[i].tl.x + 4.f, rects[i].br.y },
                                   imc(kGreen), imc(kLime), imc(kLime), imc(kGreen));
        dl->AddRect(rects[i].tl, rects[i].br, imc(tinted(kLime, 0x78)), 14.f, 0, 1.4f);
        dl->AddRectFilled(rects[i].tl, rects[i].br, imc(tinted(kGreen, 0x14)), 14.f);
      } else {
        dl->AddRect(rects[i].tl, rects[i].br, imc(0x30FFFFFF), 14.f, 0, 1.f);
      }
      dl->AddText(s_fBold, 17.f, { rects[i].tl.x + 16.f, rects[i].tl.y + 14.f },
                 imc(selected ? theme::TEXT : theme::TEXT_DIM), kCards[i].name);
      // desc: two wrapped lines
      float dy = rects[i].tl.y + 38.f;
      const char* p = kCards[i].desc;
      while (*p) {
        const char* nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[96];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = 0;
        dl->AddText(s_fSmall, 13.5f, { rects[i].tl.x + 16.f, dy }, imc(0xC89A96A0), line);
        dy += 17.f;
        if (!nl) break;
        p = nl + 1;
      }
    }
  }

  // ---- target: pick which running Minecraft to use (multiple can be open)
  static std::vector<desktop::GameInstance> s_games;
  static uint64_t s_lastScan = 0;
  if (nowMs() - s_lastScan > 600) { s_games = desktop::findGameWindows(); s_lastScan = nowMs(); }
  DWORD sel = g_ui.targetPid.load();
  bool selOk = false;
  for (auto& gi : s_games) if (gi.pid == sel) selOk = true;
  if (!selOk) { sel = s_games.empty() ? 0 : s_games.front().pid; g_ui.targetPid = sel; }

  float pyy = rects[0].br.y + 16.f;
  dl->AddText(s_fSmall, 12.5f, { pad, pyy }, imc(theme::TEXT_DIM),
             s_games.empty() ? "TARGET  ·  start minecraft, then pick it here" : "TARGET");
  pyy += 20.f;
  const float rowH = 36.f, rgap = 6.f;
  int shown = (int)std::min<size_t>(s_games.size(), 3);
  for (int i = 0; i < shown; i++) {
    desktop::GameInstance& gi = s_games[i];
    ImVec2 rtl = { pad, pyy + i * (rowH + rgap) }, rbr = { ws.x - pad, pyy + i * (rowH + rgap) + rowH };
    bool seld = gi.pid == sel;
    bool hov = ImGui::IsMouseHoveringRect(rtl, rbr);
    ImGui::SetCursorScreenPos(rtl);
    ImGui::PushID(2000 + i);
    if (ImGui::InvisibleButton("mc", { rbr.x - rtl.x, rbr.y - rtl.y }))
      g_ui.targetPid = gi.pid;
    ImGui::PopID();
    dl->AddRectFilled(rtl, rbr, imc(seld ? tinted(kGreen, 0x2A) : (hov ? kCardHover : kCard)), 10.f);
    dl->AddRect(rtl, rbr, imc(seld ? tinted(kLime, 0x90) : 0x24FFFFFF), 10.f, 0, seld ? 1.4f : 1.f);
    char title8[160]; title8[0] = 0;
    WideCharToMultiByte(CP_UTF8, 0, gi.title.c_str(), -1, title8, sizeof(title8), nullptr, nullptr);
    dl->AddText(s_fMain, 14.f, { rtl.x + 13.f, rtl.y + 9.f }, imc(seld ? theme::TEXT : theme::TEXT_DIM), title8);
    char pidb[32]; snprintf(pidb, sizeof(pidb), "PID %lu", (unsigned long)gi.pid);
    float pw = s_fSmall->CalcTextSizeA(12.5f, FLT_MAX, 0.f, pidb).x;
    dl->AddText(s_fSmall, 12.5f, { rbr.x - 13.f - pw, rtl.y + 11.f }, imc(0x809A96A0), pidb);
  }
  float pickerBottom = pyy + (shown > 0 ? shown : 1) * (rowH + rgap);

  // ---- inject button (armed only with a chosen target)
  float by = pickerBottom + 12.f;
  float bh = 60.f;
  ImVec2 btl = { pad, by }, bbr = { ws.x - pad, by + bh };
  bool armed = g_ui.targetPid.load() != 0;
  bool hovB = armed && ImGui::IsMouseHoveringRect(btl, bbr);
  bool clicked = false;
  if (armed) {
    ImGui::SetCursorScreenPos(btl);
    clicked = ImGui::InvisibleButton("inject", { bbr.x - btl.x, bbr.y - btl.y });
  }

  {
    // breathing glow behind the button
    float pulse = 0.5f + 0.5f * sinf(t * 2.2f);
    uint32_t glow = armed ? (uint32_t)(0x2E * (0.45f + 0.55f * pulse)) : 0;
    dl->AddRectFilled({ btl.x - 6.f, btl.y - 6.f }, { bbr.x + 6.f, bbr.y + 6.f },
                     imc(tinted(kGreen, glow)), 20.f);
    dl->AddRectFilled({ btl.x - 3.f, btl.y - 3.f }, { bbr.x + 3.f, bbr.y + 3.f },
                     imc(tinted(kLime, glow / 2)), 18.f);

    uint32_t cA = kButtonStart, cB = kButtonEnd;
    if (hovB) { cA = kButtonEnd; cB = 0xFF2B8043; }

    dl->AddRectFilledMultiColor(btl, bbr, imc(cA), imc(cB), imc(cB), imc(cA));

    const char* label = ph == Phase::Failed ? "RETRY" : "START";
    ImVec2 ts = s_fBold->CalcTextSizeA(21.f, FLT_MAX, 0.f, label);
    dl->AddText(s_fBold, 21.f, { (btl.x + bbr.x - ts.x) * 0.5f, btl.y + (bh - ts.y) * 0.5f },
               imc(0xFFFFFFFF), label);

  }
  if (clicked) {
    g_ui.setStatus("starting...");
    g_ui.workStartMs = nowMs();
    g_ui.phase = Phase::Working;
    g_ui.startRequested = true;
  }
  if (ph == Phase::Failed && !statusLine.empty())
    dl->AddText(s_fMain, 15.f, { pad, by + bh + 14.f }, imc(theme::RED), statusLine.c_str());
  }

  ImGui::End();
  dl->PopClipRect();
}

} // namespace grinch::loader
