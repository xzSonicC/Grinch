// Compact in-game menu with a sidebar and movable settings panels.
// Rendered between ImGui::NewFrame() and ImGui::Render(); the backdrop blur is drawn
// by gl_hook before the ImGui draw data, keyed on menu::backdropAlpha().
#include "internal/internal.h"
#include "core/branding.h"
#include "core/client.h"
#include "core/keys.h"
#include "core/theme.h"
#include "core/theme_ui.h"
#include "imgui.h"
#include "imgui_internal.h" // TempInputIsActive: the slider's Ctrl+click text entry
#include "misc/cpp/imgui_stdlib.h" // InputText over std::string (Setting::s)
#include <map>
#include <string>
#include <cmath>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <algorithm>

namespace grinch::internal::menu {

static float g_anim = 0;                       // 0 = closed, 1 = open (eased)
static std::map<std::string, float> g_knob;    // toggle knob animation per control id
static char g_search[128] = "";
static std::string g_captureTarget;            // capture id currently listening for a key
static uint64_t g_captureSeq = 0;
static std::map<std::string, bool> g_expanded; // module id -> settings expanded
static ImFont* g_fMain = nullptr;
static ImFont* g_fBold = nullptr;
static ImFont* g_fSmall = nullptr;
static ImFont* g_fLogo = nullptr;
static ImFont* g_fTiny = nullptr;

float backdropAlpha() { return g_anim; }

// ---------------------------------------------------------------- palette (0xAARRGGBB)
static constexpr uint32_t kPanel     = 0xFC131316; // windows
static constexpr uint32_t kLine      = 0x14FFFFFF; // hairlines
static constexpr uint32_t kHover     = 0x0DFFFFFF;
static constexpr uint32_t kField     = 0x12FFFFFF; // inputs, chips, slider tracks
static constexpr uint32_t kFieldHot  = 0x1FFFFFFF;
static constexpr uint32_t kText      = 0xFFEDEBEF;
static constexpr uint32_t kTextDim   = 0xFFA6A3AC;
static constexpr uint32_t kTextFaint = 0xFF6E6B75;
static uint32_t kAccent   = theme::ACCENT;   // follow the GUI Theme hue (render())
static uint32_t kAccentBg = 0x26C131DA;      // an enabled module, the selected page

static constexpr float kRowH = 28.f;   // setting rows
static constexpr float kRound = 5.f;   // rows, fields
static constexpr float kWinRound = 9.f;

// ---------------------------------------------------------------- helpers
static ImVec4 cv(uint32_t c) {
  return ImVec4(((c >> 16) & 0xFF) / 255.f, ((c >> 8) & 0xFF) / 255.f, (c & 0xFF) / 255.f, (c >> 24) / 255.f);
}
// through the style, so everything drawn by hand fades with the menu too
static ImU32 imc(uint32_t c) { return ImGui::GetColorU32(cv(c)); }

static uint32_t mix(uint32_t a, uint32_t b, float t) {
  auto ch = [&](int shift) {
    float x = ((a >> shift) & 0xFF) + (((b >> shift) & 0xFF) - (float)((a >> shift) & 0xFF)) * t;
    return (uint32_t)x << shift;
  };
  return ch(24) | ch(16) | ch(8) | ch(0);
}

static void text(ImDrawList* dl, ImFont* f, ImVec2 p, uint32_t col, const char* s) {
  dl->AddText(f, f->FontSize, p, imc(col), s);
}
static float textW(ImFont* f, const char* s) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, -1.f, s).x; }
// y that centers a line of this font in a row of height h starting at y
static float midY(ImFont* f, float y, float h) { return y + (h - f->FontSize) * 0.5f; }

// Shortened with "..." to fit; `cut` says it was (the full text then goes in the tooltip).
static std::string fit(ImFont* f, const std::string& s, float maxW, bool* cut = nullptr) {
  if (cut) *cut = false;
  if (textW(f, s.c_str()) <= maxW) return s;
  if (cut) *cut = true;
  std::string r = s;
  while (!r.empty() && textW(f, (r + "...").c_str()) > maxW) r.pop_back();
  return r + "...";
}

// Layout flows through items with no spacing: a row reserves its own space, whatever
// was placed inside it by hand.
static void rowEnd(ImVec2 p, float w, float h) {
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({ w, h });
}

// Popups and tooltips start inside the menu's zero-padding windows and would inherit it.
static void tooltip(const char* s) {
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 9.f, 7.f });
  ImGui::SetTooltip("%s", s);
  ImGui::PopStyleVar();
}

static void hairline(ImDrawList* dl, ImVec2 a, ImVec2 b) { dl->AddLine(a, b, imc(kLine), 1.f); }

static void chevron(ImDrawList* dl, ImVec2 c, bool open, uint32_t col) {
  const float s = 3.5f;
  if (open) {
    ImVec2 pts[3] = { { c.x - s, c.y - s * 0.5f }, { c.x, c.y + s * 0.5f }, { c.x + s, c.y - s * 0.5f } };
    dl->AddPolyline(pts, 3, imc(col), 0, 1.5f);
  } else {
    ImVec2 pts[3] = { { c.x - s * 0.5f, c.y - s }, { c.x + s * 0.5f, c.y }, { c.x - s * 0.5f, c.y + s } };
    dl->AddPolyline(pts, 3, imc(col), 0, 1.5f);
  }
}

// A small square button with a cross, for removing list entries.
static bool crossButton(const char* id, ImVec2 p, float sz) {
  ImGui::SetCursorScreenPos(p);
  bool clicked = ImGui::InvisibleButton(id, { sz, sz });
  bool hov = ImGui::IsItemHovered();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (hov) dl->AddRectFilled(p, { p.x + sz, p.y + sz }, imc(0x33FF5C5C), 4.f);
  ImU32 c = imc(hov ? 0xFFFF8A8A : kTextFaint);
  float m = sz * 0.5f, r = 3.5f;
  dl->AddLine({ p.x + m - r, p.y + m - r }, { p.x + m + r, p.y + m + r }, c, 1.5f);
  dl->AddLine({ p.x + m - r, p.y + m + r }, { p.x + m + r, p.y + m - r }, c, 1.5f);
  return clicked;
}

// A flat text button at p; returns its width through `outW`.
static bool flatButton(const char* label, ImVec2 p, float h, float w = 0.f) {
  float tw = textW(g_fSmall, label);
  if (w <= 0.f) w = tw + 20.f;
  ImGui::SetCursorScreenPos(p);
  bool clicked = ImGui::InvisibleButton(label, { w, h });
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, { p.x + w, p.y + h }, imc(ImGui::IsItemHovered() ? kFieldHot : kField), kRound);
  text(dl, g_fSmall, { p.x + (w - tw) * 0.5f, midY(g_fSmall, p.y, h) }, kText, label);
  return clicked;
}

// ---------------------------------------------------------------- theme
static ImFont* loadFont(const wchar_t* file, float px) {
  ImFontConfig cfg;
  cfg.OversampleH = 3;
  cfg.OversampleV = 1;
  cfg.PixelSnapH = true;
  return theme::loadSystemFont(file, px, &cfg);
}

void applyTheme() {
  theme::Fonts f = theme::applyImGui(); // first font stays the default: HUD and ESP text use it
  // drawn at their exact baked size, every size: anything else scales the atlas and blurs
  g_fMain = loadFont(L"segoeui.ttf", 18.f);
  g_fBold = loadFont(L"seguisb.ttf", 18.f);
  g_fSmall = loadFont(L"segoeui.ttf", 16.f);
  g_fLogo = loadFont(L"segoeuib.ttf", 24.f);
  g_fTiny = loadFont(L"seguisb.ttf", 13.f);
  if (!g_fTiny) g_fTiny = f.small;
  if (!g_fMain) g_fMain = f.main;
  if (!g_fBold) g_fBold = f.bold;
  if (!g_fSmall) g_fSmall = f.small;
  if (!g_fLogo) g_fLogo = f.bold;

  ImGuiStyle& st = ImGui::GetStyle();
  st.WindowRounding = kWinRound; st.ChildRounding = 0.f; st.FrameRounding = kRound;
  st.PopupRounding = 7.f; st.GrabRounding = kRound; st.ScrollbarRounding = 3.f;
  st.WindowBorderSize = 1.f; st.PopupBorderSize = 1.f;
  st.WindowPadding = { 8.f, 8.f }; st.FramePadding = { 8.f, 3.f };
  st.ItemSpacing = { 8.f, 4.f }; st.ItemInnerSpacing = { 6.f, 4.f };
  st.ScrollbarSize = 6.f; st.GrabMinSize = 10.f;
  st.Colors[ImGuiCol_Text] = cv(kText);
  st.Colors[ImGuiCol_TextDisabled] = cv(kTextFaint);
  st.Colors[ImGuiCol_WindowBg] = cv(kPanel);
  st.Colors[ImGuiCol_PopupBg] = cv(0xFF1A1A1E);
  st.Colors[ImGuiCol_Border] = cv(kLine);
  st.Colors[ImGuiCol_FrameBg] = cv(kField);
  st.Colors[ImGuiCol_FrameBgHovered] = cv(kFieldHot);
  st.Colors[ImGuiCol_FrameBgActive] = cv(kFieldHot);
  st.Colors[ImGuiCol_Button] = cv(kField);
  st.Colors[ImGuiCol_ButtonHovered] = cv(kFieldHot);
  st.Colors[ImGuiCol_ButtonActive] = cv(kAccentBg);
  st.Colors[ImGuiCol_Header] = cv(kAccentBg);
  st.Colors[ImGuiCol_HeaderHovered] = cv(kHover);
  st.Colors[ImGuiCol_HeaderActive] = cv(kAccentBg);
  st.Colors[ImGuiCol_Separator] = cv(kLine);
  st.Colors[ImGuiCol_SliderGrab] = cv(kAccent);
  st.Colors[ImGuiCol_SliderGrabActive] = cv(kAccent);
  st.Colors[ImGuiCol_CheckMark] = cv(kAccent);
  st.Colors[ImGuiCol_ScrollbarBg] = cv(0x00000000);
  st.Colors[ImGuiCol_ScrollbarGrab] = cv(0x26FFFFFF);
  st.Colors[ImGuiCol_ScrollbarGrabHovered] = cv(0x40FFFFFF);
  st.Colors[ImGuiCol_ScrollbarGrabActive] = cv(0x59FFFFFF);
  st.Colors[ImGuiCol_NavHighlight] = cv(0x00000000);
  st.Colors[ImGuiCol_TextSelectedBg] = cv(0x66C131DA);
}

// ---------------------------------------------------------------- switch (draw only; input via InvisibleButton by caller)
static constexpr ImVec2 kSwitch(28.f, 16.f);

static void drawSwitch(ImDrawList* dl, ImVec2 p, const char* id, bool on) {
  float& t = g_knob[id];
  t += ((on ? 1.f : 0.f) - t) * std::min(1.f, ImGui::GetIO().DeltaTime * 16.f);
  dl->AddRectFilled(p, { p.x + kSwitch.x, p.y + kSwitch.y }, imc(mix(0x2EFFFFFF, kAccent, t)), kSwitch.y * 0.5f);
  dl->AddCircleFilled({ p.x + 8.f + t * (kSwitch.x - 16.f), p.y + kSwitch.y * 0.5f }, 6.f, imc(mix(0xFFB8B6BC, 0xFFFFFFFF, t)), 20);
}

static std::string keyChipLabel(const char* id, int key, const char* unset) {
  return g_captureTarget == id ? "Press a key" : key ? keys::name(key) : unset;
}
static float keyChipWidth(const char* id, int key, const char* unset) {
  return textW(g_fSmall, keyChipLabel(id, key, unset).c_str()) + 16.f;
}

// Key capture chip, right edge at `right`. Shows the current key; click then press any key
// (Esc clears, a click elsewhere or the menu key cancels).
static void keyChip(const char* id, int* key, float right, float y, float rowH, const char* unset = "None") {
  bool capturing = g_captureTarget == id;
  std::string label = keyChipLabel(id, *key, unset);
  float w = keyChipWidth(id, *key, unset), h = 22.f;
  ImVec2 p{ right - w, y + (rowH - h) * 0.5f };
  ImGui::SetCursorScreenPos(p);
  if (ImGui::InvisibleButton("##key", { w, h })) {
    g_captureTarget = id;
    g_captureSeq = client().keySeq.load();
  }
  bool hov = ImGui::IsItemHovered();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, { p.x + w, p.y + h }, imc(capturing ? kAccentBg : hov ? kFieldHot : kField), kRound);
  text(dl, g_fSmall, { p.x + 8.f, midY(g_fSmall, p.y, h) }, capturing ? kText : *key ? kText : kTextFaint, label.c_str());
  if (!capturing) return;
  if (client().keySeq.load() != g_captureSeq) {
    int k = client().lastKey.load();
    if (k != client().menuKey) {
      *key = (k == keys::K_ESCAPE) ? 0 : k;
      client().scheduleSave();
    }
    g_captureTarget.clear();
  } else if (!hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    g_captureTarget.clear();
  }
}

// The bind button on a module's row, left of `right`. Always there once bound or listening;
// otherwise only while the row is hovered, so a column of unbound modules stays quiet.
// Returns the width it took, so the row's own click area can stop short of it.
static float rowBindWidth(Module& m, ImVec2 rowMin, ImVec2 rowMax, std::string& id) {
  id = "bind:" + m.id;
  bool show = m.bindKey || g_captureTarget == id ||
              // still hovered while it is held down, or the button would vanish mid-click
              (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseHoveringRect(rowMin, rowMax));
  return show ? keyChipWidth(id.c_str(), m.bindKey, "Bind") + 4.f : 0.f;
}
static void rowBind(Module& m, const std::string& id, float right, float y, float rowH) {
  keyChip(id.c_str(), &m.bindKey, right, y, rowH, "Bind");
  if (ImGui::IsItemHovered() && g_captureTarget != id)
    tooltip(("Hotkey that toggles " + m.name + ". Click, then press a key (Esc clears).").c_str());
}

// Left half of a setting row. The tooltip also carries the full label when it had to be cut.
static void settingLabel(ImVec2 p, float maxW, float h, const std::string& label, const std::string& tip) {
  bool cut = false;
  std::string shown = fit(g_fSmall, label, maxW, &cut);
  text(ImGui::GetWindowDrawList(), g_fSmall, { p.x, midY(g_fSmall, p.y, h) }, kTextDim, shown.c_str());
  ImGui::SetCursorScreenPos(p);
  ImGui::Dummy({ std::max(1.f, maxW), h });
  if ((cut || !tip.empty()) && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_NoSharedDelay)) {
    tooltip((cut && !tip.empty() ? label + "\n" + tip : cut ? label : tip).c_str());
  }
}

// The module's own hotkey (toggles it while playing). First row of every module's settings.
static void bindControl(Module& m, float w) {
  ImGui::PushID("bind");
  ImVec2 p = ImGui::GetCursorScreenPos();
  settingLabel(p, w * 0.45f, kRowH, "Bind", "Hotkey that toggles " + m.name + ". Click, then press a key (Esc clears).");
  std::string id = "bind:" + m.id;
  keyChip(id.c_str(), &m.bindKey, p.x + w, p.y, kRowH);
  rowEnd(p, w, kRowH);
  ImGui::PopID();
}

// Power button. One click: settings saved, then the engine exits through its normal
// teardown (temp copy erased), or in internal the swap hook turns everything off.
static void shutdownButton(ImDrawList* dl, ImVec2 tl) {
  if (!client().shutdownAvailable.load()) return;
  constexpr float kPi = 3.14159265f;
  const float sz = 24.f;
  ImGui::SetCursorScreenPos(tl);
  if (ImGui::InvisibleButton("##shutdown", { sz, sz })) client().requestShutdown();
  bool hov = ImGui::IsItemHovered();
  if (hov) tooltip("Close Grinch");
  if (hov) dl->AddRectFilled(tl, { tl.x + sz, tl.y + sz }, imc(0x33FF5C5C), kRound);
  ImU32 pc = imc(hov ? 0xFFFF8A8A : kTextFaint);
  ImVec2 ct{ tl.x + sz * 0.5f, tl.y + sz * 0.5f + 0.5f };
  dl->PathArcTo(ct, 5.5f, kPi * -0.25f, kPi * 1.25f, 16); // ring, open at the top
  dl->PathStroke(pc, 0, 1.5f);
  dl->AddLine({ ct.x, ct.y - 7.f }, { ct.x, ct.y - 2.f }, pc, 1.5f);
}

// ---------------------------------------------------------------- setting controls
// Every setting is one row: label left, control right. Sliders add a track beneath.
static void settingControl(Module& m, Setting& s, float w) {
  (void)m;
  ImGui::PushID(s.id.c_str());
  ImGui::PushFont(g_fSmall);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  float rowH = kRowH;
  switch (s.type) {
    case SettingType::Bool: {
      // the whole row is the switch
      if (ImGui::InvisibleButton("sw", { w, rowH })) { s.b = !s.b; client().scheduleSave(); }
      bool hov = ImGui::IsItemHovered();
      if (hov) dl->AddRectFilled({ p.x - 4.f, p.y }, { p.x + w, p.y + rowH }, imc(kHover), kRound);
      settingLabel(p, w - kSwitch.x - 12.f, rowH, s.label, s.tooltip);
      drawSwitch(dl, { p.x + w - kSwitch.x - 4.f, p.y + (rowH - kSwitch.y) * 0.5f }, s.id.c_str(), s.b);
      break;
    }
    case SettingType::Float: {
      rowH = 42.f;
      char fmt[16], val[32];
      snprintf(fmt, sizeof(fmt), "%%.%df", s.decimals);
      snprintf(val, sizeof(val), fmt, s.f);
      float vw = textW(g_fSmall, val);
      settingLabel({ p.x, p.y + 2.f }, w - vw - 10.f, 20.f, s.label, s.tooltip);
      // ImGui's own slider underneath (dragging, Ctrl+click to type a value), a thin track on top of it
      ImGui::SetCursorScreenPos({ p.x, p.y + 21.f });
      ImGui::SetNextItemWidth(w);
      ImGuiID sid = ImGui::GetID("##f");
      bool typing = ImGui::TempInputIsActive(sid);
      if (!typing) {
        for (ImGuiCol c : { ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive,
                            ImGuiCol_SliderGrab, ImGuiCol_SliderGrabActive, ImGuiCol_Text })
          ImGui::PushStyleColor(c, 0u);
      }
      ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { 4.f, 0.f });
      float v = s.f;
      if (ImGui::SliderFloat("##f", &v, s.min, s.max, fmt)) { s.f = v; client().scheduleSave(); }
      bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
      ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
      ImGui::PopStyleVar();
      if (!typing) {
        ImGui::PopStyleColor(6);
        text(dl, g_fSmall, { p.x + w - vw, p.y + 2.f + (20.f - g_fSmall->FontSize) * 0.5f }, hot ? kText : kTextDim, val);
        float t = s.max > s.min ? std::clamp((s.f - s.min) / (s.max - s.min), 0.f, 1.f) : 0.f;
        float y = (a.y + b.y) * 0.5f, x0 = a.x + 7.f, x1 = b.x - 7.f, x = x0 + t * (x1 - x0); // the slider's grab travel
        dl->AddRectFilled({ a.x, y - 1.5f }, { b.x, y + 1.5f }, imc(kFieldHot), 1.5f);
        dl->AddRectFilled({ a.x, y - 1.5f }, { x, y + 1.5f }, imc(kAccent), 1.5f);
        dl->AddCircleFilled({ x, y }, hot ? 6.f : 5.f, imc(0xFFFFFFFF), 20);
      }
      break;
    }
    case SettingType::Enum: {
      float cw = std::min(w * 0.55f, 200.f);
      settingLabel(p, w - cw - 8.f, rowH, s.label, s.tooltip);
      ImGui::SetCursorScreenPos({ p.x + w - cw, p.y + 3.f });
      ImGui::SetNextItemWidth(cw);
      const char* cur = (s.i >= 0 && s.i < (int)s.options.size()) ? s.options[s.i].c_str() : "";
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 8.f, 6.f });
      bool open = ImGui::BeginCombo("##e", cur, ImGuiComboFlags_NoArrowButton);
      ImGui::PopStyleVar();
      ImVec2 fb = ImGui::GetItemRectMax(), fa = ImGui::GetItemRectMin();
      chevron(dl, { fb.x - 12.f, (fa.y + fb.y) * 0.5f }, true, kTextDim);
      if (open) {
        for (int i = 0; i < (int)s.options.size(); i++)
          if (ImGui::Selectable(s.options[i].c_str(), i == s.i)) { s.i = i; client().scheduleSave(); }
        ImGui::EndCombo();
      }
      break;
    }
    case SettingType::Key: {
      settingLabel(p, w * 0.45f, rowH, s.label, s.tooltip);
      std::string id = "key:" + s.id;
      keyChip(id.c_str(), &s.key, p.x + w, p.y, rowH);
      break;
    }
    case SettingType::Color: {
      settingLabel(p, w - 28.f, rowH, s.label, s.tooltip);
      ImGui::SetCursorScreenPos({ p.x + w - 20.f, p.y + 5.f });
      float col[4] = { ((s.color >> 16) & 0xFF) / 255.f, ((s.color >> 8) & 0xFF) / 255.f, (s.color & 0xFF) / 255.f, (s.color >> 24) / 255.f };
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 10.f, 10.f });
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 8.f, 6.f });
      ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { 0.f, 0.f });
      if (ImGui::ColorEdit4("##c", col, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel |
                                         ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf)) {
        auto byte = [](float x) { return (uint32_t)(std::clamp(x, 0.f, 1.f) * 255.f + 0.5f); };
        s.color = (byte(col[3]) << 24) | (byte(col[0]) << 16) | (byte(col[1]) << 8) | byte(col[2]);
        client().scheduleSave();
      }
      ImGui::PopStyleVar(3);
      break;
    }
    case SettingType::Str: {
      rowH = 52.f;
      settingLabel(p, w, 22.f, s.label, s.tooltip);
      ImGui::SetCursorScreenPos({ p.x, p.y + 23.f });
      ImGui::SetNextItemWidth(w);
      if (ImGui::InputText("##s", &s.s)) client().scheduleSave();
      break;
    }
  }
  rowEnd(p, w, rowH);
  ImGui::PopFont();
  ImGui::PopID();
}

static void starShape(ImDrawList* dl, ImVec2 c, float r, uint32_t color, bool filled) {
  constexpr float kPi = 3.14159265f;
  ImVec2 pts[10];
  for (int i = 0; i < 10; i++) {
    float a = -kPi * 0.5f + i * kPi * 0.2f, rad = i % 2 ? r * 0.45f : r;
    pts[i] = { c.x + std::cos(a) * rad, c.y + std::sin(a) * rad };
  }
  if (filled) for (int i = 0; i < 10; i++) dl->AddTriangleFilled(c, pts[i], pts[(i + 1) % 10], imc(color));
  else dl->AddPolyline(pts, 10, imc(color), ImDrawFlags_Closed, 1.4f);
}

// The star: this module goes in the Favorites panel and tab.
static void favoriteControl(Module& m, float w) {
  ImGui::PushID("fav");
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (ImGui::InvisibleButton("##fav", { w, kRowH })) { m.favorite = !m.favorite; client().scheduleSave(); }
  if (ImGui::IsItemHovered()) dl->AddRectFilled({ p.x - 4.f, p.y }, { p.x + w, p.y + kRowH }, imc(kHover), kRound);
  text(dl, g_fSmall, { p.x, midY(g_fSmall, p.y, kRowH) }, kTextDim, "Favorite");
  starShape(dl, { p.x + w - 14.f, p.y + kRowH * 0.5f }, 7.f, m.favorite ? kAccent : kTextFaint, m.favorite);
  rowEnd(p, w, kRowH);
  ImGui::PopID();
}

static void moduleSettingRows(Module& m, float w) {
  for (auto& s : m.settings) {
    // The Settings panel has dedicated controls for these options.
    if (s.id == "options-gui-hue" || s.id == "options-menu-background" || s.id == "options-menu-blur") continue;
    settingControl(m, s, w);
  }
}

static void moduleSettings(Module& m, float w) {
  bindControl(m, w);
  favoriteControl(m, w);
  moduleSettingRows(m, w);
}

static void selectProfile(const std::string& name) {
  if (!client().worldModulesAvailable()) {
    client().notify("Load profiles from the title screen or a local world.");
    return;
  }
  for (auto& m : client().mm().modules)
    if (m->enabled.load()) m->setEnabled(false);
  if (client().loadConfig(name)) client().currentConfig = name;
}

static bool searchMatches(const Module& m, const std::string& q) {
  if (q.empty()) return true;
  return contains(lower(m.name), q) || contains(lower(m.id), q);
}

static constexpr ImGuiWindowFlags kBareWindow = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar;

// One module row: click toggles, right-click or the chevron expands settings below.
static void clickRow(Module* m, float rowH = kRowH) {
  const float w = ImGui::GetContentRegionAvail().x, chevW = 24.f;
  bool expanded = g_expanded[m->id], on = m->enabled.load();
  ImVec2 c = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  std::string bindId;
  const float bindW = rowBindWidth(*m, c, { c.x + w, c.y + rowH }, bindId);

  if (ImGui::InvisibleButton("##row", { w - chevW - bindW, rowH }, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight)) {
    if (ImGui::GetIO().MouseReleased[ImGuiMouseButton_Right]) g_expanded[m->id] = expanded = !expanded;
    else { client().setModuleEnabled(m, !on); on = m->enabled.load(); }
  }
  bool hot = ImGui::IsItemHovered();
  if (hot && !m->desc.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay))
    tooltip(m->desc.c_str());
  ImGui::SetCursorScreenPos({ c.x + w - chevW, c.y });
  if (ImGui::InvisibleButton("##chev", { chevW, rowH })) g_expanded[m->id] = expanded = !expanded;
  bool chevHot = ImGui::IsItemHovered();

  if (on) dl->AddRectFilled(c, { c.x + w, c.y + rowH }, imc(kAccentBg), kRound);
  else if (hot || chevHot || bindW > 0.f && !m->bindKey) dl->AddRectFilled(c, { c.x + w, c.y + rowH }, imc(kHover), kRound);
  if (bindW > 0.f) { ImGui::PushFont(g_fSmall); rowBind(*m, bindId, c.x + w - chevW, c.y, rowH); ImGui::PopFont(); }
  float nameRight = c.x + w - chevW - bindW - 4.f;
  text(dl, g_fMain, { c.x + 9.f, midY(g_fMain, c.y, rowH) }, on ? 0xFFFFFFFF : kTextDim, fit(g_fMain, m->name, nameRight - c.x - 9.f).c_str());
  chevron(dl, { c.x + w - chevW * 0.5f, c.y + rowH * 0.5f }, expanded, chevHot || expanded ? kText : kTextFaint);
  rowEnd(c, w, rowH);

  if (expanded) {
    ImVec2 g{ c.x + 10.f, c.y + rowH + 2.f };
    ImGui::SetCursorScreenPos(g);
    ImGui::BeginGroup();
    moduleSettings(*m, w - 12.f);
    ImGui::EndGroup();
    float bottom = ImGui::GetItemRectMax().y;
    hairline(dl, { c.x + 4.f, g.y }, { c.x + 4.f, bottom });
    ImGui::Dummy({ w, 4.f });
  }
}

// =================================================================
//  SIDEBAR (a column of categories, panels open beside it)
// =================================================================
enum SidePanel { PCombat, PVisual, PMovement, PUtility, POptions, PProfiles, PFriends, PMacros, PFavorites, POverlays, PCount };
enum SideIcon { ICombat, IVisual, IMovement, IUtility, IGear, IProfiles, IFriends, IMacros, IStar, IOverlays, ISearch, IInventory, ITarget, IRadar, ISwitch, IPin, IBack };
static const char* kSideNames[PCount] = { "Combat", "Visual", "Movement", "Utility", "Settings", "Profiles", "Friends", "Macros", "Favorites", "Overlays" };
static const SideIcon kSideIcons[PCount] = { ICombat, IVisual, IMovement, IUtility, IGear, IProfiles, IFriends, IMacros, IStar, IOverlays };
// the module with a row of its own under MISC, and not in its category's panel
static const char* sideOwnModule(int panel) { return panel == PMacros ? "macros" : nullptr; }

// What can be dragged in the Quality of Life screen, and what its two tabs list.
struct HudElement { const char* id; const char* label; SideIcon icon; };
static const HudElement kHudElements[] = {
  { "hud", "Text GUI", IProfiles }, { "duel-info", "Duel Info", ICombat }, { "target-info", "Target Info", ITarget },
  { "radar", "Radar", IRadar }, { "inventory-hud", "Inventory", IInventory },
  { "prime-chunk-finder", "Prime Chunk Finder", IUtility }, { "player-bypass", "Player Bypass", IRadar },
};
static const char* kQolGame[] = {
  "freelook", "ambience", "animations", "weather", "no-bounce", "render-optimizer", "totem-animation", "chat", "hit-effect",
  "jump-circles", "trails", "anti-resource-pack", "name-hider", "streamer-mode", "shield-renderer", "health-indicators",
  "heart-indicators-math", "name-tags", "pearl-trajectory", "trajectories",
};
static const HudElement* hudElement(const std::string& id) {
  for (auto& h : kHudElements) if (id == h.id) return &h;
  return nullptr;
}
static std::string shownName(const Module& m) {
  const HudElement* h = hudElement(m.id);
  return h ? h->label : m.name;
}

struct SideState {
  ImVec2 pos{ 0, 0 };
  float contentH = 300.f; // body content height measured last frame -> window height
  bool open = false, collapsed = false, placed = false, dragging = false;
};
static SideState g_side[PCount];
static ImVec2 g_mainPos{ 24.f, 68.f }; // under the search pill: panels open level with it
static float g_mainH = 0.f;
static bool g_newProfile = false, g_newProfileFocus = false;
static bool g_friendSettings = false;
static std::string g_settingsPage;   // the Options-category module open in Settings
static bool g_qol = false;           // the Quality of Life screen instead of the column
static bool g_qolMin = false;        // its grid folded up, to see the HUD behind it
static int g_qolTab = 1;             // 0 favorite, 1 all, 2 HUD, 3 game
static ImVec2 g_qolPos{ -1.f, -1.f };

static constexpr uint32_t kSideBg     = 0xFF1C1C1E;
static constexpr uint32_t kSideHead   = 0xFF151517; // title, the MISC band
static constexpr uint32_t kSideOpen   = 0x14FFFFFF; // a row whose panel is open
static constexpr uint32_t kOutline    = 0x26FFFFFF;
static constexpr uint32_t kPill       = 0xFFE8E8EA; // the loaded profile
static constexpr uint32_t kPillText   = 0xFF18181A;
static constexpr float kSideW = 252.f, kSideRow = 42.f, kSideTop = 52.f, kSideBand = 28.f, kSideFoot = 40.f;
static constexpr float kPanelHead = 44.f, kSideGap = 8.f, kPanelRow = 32.f, kPanelPad = 8.f;

static void chevronUp(ImDrawList* dl, ImVec2 c, uint32_t col) {
  const float s = 3.5f;
  ImVec2 pts[3] = { { c.x - s, c.y + s * 0.5f }, { c.x, c.y - s * 0.5f }, { c.x + s, c.y + s * 0.5f } };
  dl->AddPolyline(pts, 3, imc(col), 0, 1.5f);
}

// Drawn, so they stay sharp at any size and need no icon font. About 16 px, centered on c.
static void sideIcon(ImDrawList* dl, SideIcon icon, ImVec2 c, uint32_t color) {
  constexpr float kPi = 3.14159265f;
  const ImU32 col = imc(color);
  const float th = 1.6f;
  switch (icon) {
    case ICombat: // a sword
      dl->AddLine({ c.x - 3.f, c.y + 3.f }, { c.x + 7.f, c.y - 7.f }, col, th + 0.4f);
      dl->AddLine({ c.x - 6.f, c.y }, { c.x, c.y + 6.f }, col, th);
      dl->AddLine({ c.x - 3.f, c.y + 3.f }, { c.x - 7.f, c.y + 7.f }, col, th + 0.4f);
      break;
    case IVisual: // an eye
      dl->AddBezierQuadratic({ c.x - 8.f, c.y }, { c.x, c.y - 9.f }, { c.x + 8.f, c.y }, col, th);
      dl->AddBezierQuadratic({ c.x - 8.f, c.y }, { c.x, c.y + 9.f }, { c.x + 8.f, c.y }, col, th);
      dl->AddCircleFilled(c, 2.4f, col, 16);
      break;
    case IMovement: // forward, twice
      for (float dx : { -5.f, 2.f }) {
        ImVec2 pts[3] = { { c.x + dx, c.y - 6.f }, { c.x + dx + 5.f, c.y }, { c.x + dx, c.y + 6.f } };
        dl->AddPolyline(pts, 3, col, 0, th + 0.3f);
      }
      break;
    case IUtility: // a wrench
      dl->AddLine({ c.x - 6.f, c.y + 6.f }, { c.x + 1.5f, c.y - 1.5f }, col, th + 0.8f);
      dl->PathArcTo({ c.x + 3.5f, c.y - 3.5f }, 4.f, kPi * 0.1f, kPi * 1.4f, 14); // open towards the top right
      dl->PathStroke(col, 0, th + 0.2f);
      break;
    case IGear:
      dl->AddCircle(c, 4.2f, col, 20, 2.6f);
      for (int i = 0; i < 8; i++) { // short and thick, or it reads as a sun
        float a = i * kPi * 0.25f, ca = std::cos(a), sa = std::sin(a);
        dl->AddLine({ c.x + ca * 4.8f, c.y + sa * 4.8f }, { c.x + ca * 7.4f, c.y + sa * 7.4f }, col, 2.8f);
      }
      break;
    case IProfiles: // stacked lines
      dl->AddLine({ c.x - 7.f, c.y - 4.f }, { c.x + 3.f, c.y - 4.f }, col, th + 0.4f);
      dl->AddLine({ c.x - 7.f, c.y + 0.5f }, { c.x + 7.f, c.y + 0.5f }, col, th + 0.4f);
      dl->AddLine({ c.x - 7.f, c.y + 5.f }, { c.x + 1.f, c.y + 5.f }, col, th + 0.4f);
      break;
    case IFriends: { // two people
      for (float dx : { 3.5f, -2.5f }) {
        dl->AddCircleFilled({ c.x + dx, c.y - 3.5f }, 2.8f, col, 14);
        dl->PathArcTo({ c.x + dx, c.y + 6.f }, 5.f, kPi, kPi * 2.f, 12);
        dl->PathStroke(col, 0, th);
      }
      break;
    }
    case IMacros: // a keyboard
      dl->AddRect({ c.x - 8.f, c.y - 5.f }, { c.x + 8.f, c.y + 5.f }, col, 2.f, 0, th);
      for (float dx : { -4.f, 0.f, 4.f }) dl->AddCircleFilled({ c.x + dx, c.y - 1.5f }, 1.f, col, 8);
      dl->AddLine({ c.x - 4.f, c.y + 2.f }, { c.x + 4.f, c.y + 2.f }, col, th);
      break;
    case ISearch:
      dl->AddCircle({ c.x - 1.5f, c.y - 1.5f }, 5.f, col, 18, th);
      dl->AddLine({ c.x + 2.f, c.y + 2.f }, { c.x + 6.5f, c.y + 6.5f }, col, th + 0.4f);
      break;
    case IStar: { // with lines beside it: a list of favorites
      starShape(dl, { c.x - 1.5f, c.y - 1.f }, 6.f, color, true);
      dl->AddLine({ c.x + 3.f, c.y + 2.5f }, { c.x + 8.f, c.y + 2.5f }, col, th);
      dl->AddLine({ c.x + 1.f, c.y + 6.f }, { c.x + 8.f, c.y + 6.f }, col, th);
      break;
    }
    case IOverlays: // tiles
      dl->AddRectFilled({ c.x - 7.f, c.y - 7.f }, { c.x - 1.f, c.y + 2.f }, col, 1.5f);
      dl->AddRectFilled({ c.x + 1.f, c.y - 7.f }, { c.x + 7.f, c.y - 2.f }, col, 1.5f);
      dl->AddRectFilled({ c.x + 1.f, c.y }, { c.x + 7.f, c.y + 7.f }, col, 1.5f);
      dl->AddRectFilled({ c.x - 7.f, c.y + 4.f }, { c.x - 1.f, c.y + 7.f }, col, 1.f);
      break;
    case IInventory: // a case
      dl->AddRect({ c.x - 7.5f, c.y - 3.5f }, { c.x + 7.5f, c.y + 6.5f }, col, 2.f, 0, th);
      dl->AddRect({ c.x - 3.f, c.y - 6.5f }, { c.x + 3.f, c.y - 3.5f }, col, 1.f, 0, th);
      dl->AddLine({ c.x - 7.f, c.y + 1.f }, { c.x + 7.f, c.y + 1.f }, col, th);
      break;
    case ITarget:
      dl->AddCircle(c, 5.f, col, 18, th);
      dl->AddCircleFilled(c, 1.6f, col, 10);
      for (int i = 0; i < 4; i++) {
        float a = i * kPi * 0.5f, ca = std::cos(a), sa = std::sin(a);
        dl->AddLine({ c.x + ca * 5.f, c.y + sa * 5.f }, { c.x + ca * 8.f, c.y + sa * 8.f }, col, th);
      }
      break;
    case IRadar:
      dl->AddCircle(c, 7.5f, col, 22, th);
      dl->AddCircle(c, 3.5f, col, 14, th - 0.4f);
      dl->AddLine(c, { c.x + 5.4f, c.y - 5.4f }, col, th);
      break;
    case ISwitch: { // two ways: the column, the Quality of Life screen
      dl->AddRect({ c.x - 2.f, c.y - 6.f }, { c.x + 8.f, c.y + 6.f }, col, 2.f, 0, th);
      dl->AddLine({ c.x + 1.f, c.y - 2.f }, { c.x + 5.f, c.y - 2.f }, col, th);
      dl->AddLine({ c.x + 1.f, c.y + 2.f }, { c.x + 5.f, c.y + 2.f }, col, th);
      ImVec2 u[3] = { { c.x - 9.f, c.y - 3.f }, { c.x - 6.5f, c.y - 6.f }, { c.x - 4.f, c.y - 3.f } };
      ImVec2 d[3] = { { c.x - 9.f, c.y + 3.f }, { c.x - 6.5f, c.y + 6.f }, { c.x - 4.f, c.y + 3.f } };
      dl->AddPolyline(u, 3, col, 0, th);
      dl->AddPolyline(d, 3, col, 0, th);
      dl->AddLine({ c.x - 6.5f, c.y - 6.f }, { c.x - 6.5f, c.y + 6.f }, col, th);
      break;
    }
    case IPin:
      dl->AddLine({ c.x - 2.f, c.y + 2.f }, { c.x - 6.f, c.y + 6.f }, col, th);
      dl->AddLine({ c.x - 4.f, c.y - 2.f }, { c.x + 2.f, c.y + 4.f }, col, th + 0.6f);
      dl->AddLine({ c.x - 1.f, c.y + 1.f }, { c.x + 4.f, c.y - 4.f }, col, th + 2.f);
      break;
    case IBack: {
      dl->AddCircleFilled(c, 8.f, imc(kFieldHot), 20);
      ImVec2 pts[3] = { { c.x + 1.5f, c.y - 3.5f }, { c.x - 2.f, c.y }, { c.x + 1.5f, c.y + 3.5f } };
      dl->AddPolyline(pts, 3, col, 0, th);
      break;
    }
  }
}

// A small square icon button; `on` keeps it lit.
static bool sideIconButton(const char* id, SideIcon icon, ImVec2 p, float sz, bool on, const char* tip) {
  ImGui::SetCursorScreenPos(p);
  bool clicked = ImGui::InvisibleButton(id, { sz, sz });
  bool hov = ImGui::IsItemHovered();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (hov) dl->AddRectFilled(p, { p.x + sz, p.y + sz }, imc(kFieldHot), kRound);
  sideIcon(dl, icon, { p.x + sz * 0.5f, p.y + sz * 0.5f }, on || hov ? kText : kTextDim);
  if (hov) tooltip(tip);
  return clicked;
}

// Keeps the place a panel was dragged to; a new one takes the first free spot beside the column.
static void sideOpen(int i) {
  SideState& sp = g_side[i];
  sp.open = true;
  sp.collapsed = false;
  if (const char* own = sideOwnModule(i)) g_expanded[own] = true; // its settings are what this panel is for
  if (i == POptions) g_settingsPage.clear();
  if (sp.placed) return;
  sp.placed = true;
  const ImVec2 disp = ImGui::GetIO().DisplaySize;
  if (i == PProfiles && g_mainPos.y + g_mainH + kSideGap + 300.f <= disp.y) { // under the column when it fits
    sp.pos = { g_mainPos.x, g_mainPos.y + g_mainH + kSideGap };
    return;
  }
  for (int k = 1; g_mainPos.x + k * (kSideW + kSideGap) + kSideW <= disp.x; k++) {
    float x = g_mainPos.x + k * (kSideW + kSideGap);
    bool free = true;
    for (int o = 0; o < PCount; o++)
      if (o != i && g_side[o].open && g_side[o].pos.x < x + kSideW && g_side[o].pos.x + kSideW > x) free = false;
    if (free) { sp.pos = { x, g_mainPos.y }; return; }
  }
  // no room left: stacked over the others, offset so each title still shows
  int open = 0;
  for (auto& o : g_side) if (o.open) open++;
  sp.pos = { std::min(g_mainPos.x + kSideW + kSideGap + open * 24.f, std::max(4.f, disp.x - kSideW - 4.f)), g_mainPos.y + open * 24.f };
}
static void sideToggle(int i) {
  if (g_side[i].open) g_side[i].open = false;
  else sideOpen(i);
}

// One row of the column: icon, name, an optional chip, a chevron. The whole row toggles its panel.
static void sideRow(int panel, ImVec2 p, const std::string& chip = "") {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImGui::SetCursorScreenPos(p);
  if (ImGui::InvisibleButton(kSideNames[panel], { kSideW, kSideRow })) sideToggle(panel);
  bool hov = ImGui::IsItemHovered(), open = g_side[panel].open;
  if (open || hov) dl->AddRectFilled(p, { p.x + kSideW, p.y + kSideRow }, imc(open ? kSideOpen : kHover));
  uint32_t col = open || hov ? 0xFFFFFFFF : kText;
  sideIcon(dl, kSideIcons[panel], { p.x + 26.f, p.y + kSideRow * 0.5f }, col);
  text(dl, g_fMain, { p.x + 46.f, midY(g_fMain, p.y, kSideRow) }, col, kSideNames[panel]);
  chevron(dl, { p.x + kSideW - 20.f, p.y + kSideRow * 0.5f }, false, open || hov ? kText : kTextFaint);
  if (chip.empty()) return;
  float left = p.x + 46.f + textW(g_fMain, kSideNames[panel]) + 12.f, right = p.x + kSideW - 34.f;
  bool cut = false;
  std::string shown = fit(g_fTiny, chip, right - left - 16.f, &cut);
  float cw = textW(g_fTiny, shown.c_str()) + 16.f, h = 24.f, y = p.y + (kSideRow - h) * 0.5f;
  dl->AddRectFilled({ right - cw, y }, { right, y + h }, imc(kField), 4.f);
  text(dl, g_fTiny, { right - cw + 8.f, midY(g_fTiny, y, h) }, kTextDim, shown.c_str());
  if (cut && hov) tooltip(chip.c_str());
}

// The column itself.
static void drawSideMain() {
  ImGuiIO& io = ImGui::GetIO();
  const ImVec2 disp = io.DisplaySize;
  g_mainH = kSideTop + 4 * kSideRow + kSideBand + 3 * kSideRow + kSideFoot;
  g_mainPos.x = std::clamp(g_mainPos.x, 4.f, std::max(4.f, disp.x - kSideW - 4.f));
  g_mainPos.y = std::clamp(g_mainPos.y, 4.f, std::max(4.f, disp.y - kSideTop - 4.f));

  ImGui::SetNextWindowPos(g_mainPos, ImGuiCond_Always);
  ImGui::SetNextWindowSize({ kSideW, g_mainH }, ImGuiCond_Always);
  ImGui::Begin("##sidemain", nullptr, kBareWindow | ImGuiWindowFlags_NoFocusOnAppearing);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p0 = ImGui::GetWindowPos(), p1{ p0.x + kSideW, p0.y + g_mainH };

  // title: drag it to move the column (the panels stay where they are)
  dl->AddRectFilled(p0, { p1.x, p0.y + kSideTop }, imc(kSideHead), kWinRound, ImDrawFlags_RoundCornersTop);
  ImGui::SetCursorScreenPos(p0);
  ImGui::InvisibleButton("##sidedrag", { kSideW - 48.f, kSideTop });
  if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.f)) {
    g_mainPos.x += io.MouseDelta.x;
    g_mainPos.y += io.MouseDelta.y;
  }
  if (ImGui::IsItemHovered() && !ImGui::IsItemActive() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay))
    tooltip((keys::name(client().menuKey) + " closes the menu. Drag here to move it.").c_str());
  text(dl, g_fLogo, { p0.x + 18.f, midY(g_fLogo, p0.y, kSideTop) }, 0xFFFFFFFF, branding::name);
  if (sideIconButton("##gear", IGear, { p1.x - 40.f, p0.y + (kSideTop - 28.f) * 0.5f }, 28.f, g_side[POptions].open, "Options")) sideToggle(POptions);

  float y = p0.y + kSideTop;
  for (int i : { PCombat, PVisual, PMovement, PUtility }) { sideRow(i, { p0.x, y }); y += kSideRow; }

  dl->AddRectFilled({ p0.x, y }, { p1.x, y + kSideBand }, imc(kSideHead));
  text(dl, g_fTiny, { p0.x + 18.f, midY(g_fTiny, y, kSideBand) }, kTextFaint, "MISC");
  y += kSideBand;
  sideRow(PFriends, { p0.x, y }); y += kSideRow;
  sideRow(PProfiles, { p0.x, y }, client().currentConfig); y += kSideRow;
  sideRow(PMacros, { p0.x, y }); y += kSideRow;

  hairline(dl, { p0.x, y + 0.5f }, { p1.x, y + 0.5f });
  float fy = y + (kSideFoot - 24.f) * 0.5f;
  char fps[16];
  snprintf(fps, sizeof(fps), "%d fps", client().fps);
  text(dl, g_fTiny, { p0.x + 18.f, midY(g_fTiny, y, kSideFoot) }, kTextFaint, fps);
  ImGui::End();
}

static std::string shownName(const Module& m);
static void modulePopup(Module& m);
static void kebab(ImDrawList* dl, ImVec2 c, uint32_t col);

// The small bar at the top: the way into the Quality of Life screen and back, and the search.
// Typing drops the results down out of the bar itself, with the rest of the best match in
// faint letters after what you typed: Tab takes it.
static constexpr float kPillW = 300.f, kPillH = 44.f, kPillY = 12.f, kPillGap = 6.f, kSearchRow = 42.f;
static constexpr int kSearchMaxRows = 8;
static std::string g_completion;
static std::string g_searchOpenId;  // the result with its settings open under it
static float g_searchContentH = 0.f; // the results' height last frame: settings make it vary

static int searchComplete(ImGuiInputTextCallbackData* d) {
  if (g_completion.empty()) return 0;
  d->DeleteChars(0, d->BufTextLen);
  d->InsertChars(0, g_completion.c_str());
  return 0;
}

// Names that start with the text first, then names that contain it.
static std::vector<Module*> searchFind(const std::string& q) {
  std::vector<Module*> first, rest;
  if (q.empty()) return first;
  for (auto& m : client().mm().modules) {
    std::string name = lower(shownName(*m));
    if (name.rfind(q, 0) == 0) first.push_back(m.get());
    else if (contains(name, q) || contains(lower(m->name), q) || contains(lower(m->id), q)) rest.push_back(m.get());
  }
  std::stable_sort(first.begin(), first.end(), [](Module* a, Module* b) { return shownName(*a).size() < shownName(*b).size(); });
  first.insert(first.end(), rest.begin(), rest.end());
  return first;
}

static void searchRow(Module& m, float w) {
  ImGui::PushID(m.id.c_str());
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 r = ImGui::GetCursorScreenPos();
  const float dotsW = 32.f, starW = 28.f;
  bool on = m.enabled.load(), open = g_searchOpenId == m.id;
  std::string bindId = "bind:" + m.id;
  // open: the star and the bind button sit in the row, its settings below it
  const float chipW = open ? keyChipWidth(bindId.c_str(), m.bindKey, "Bind") : 0.f;
  const float extras = open ? chipW + starW + 4.f : 0.f;
  // the row toggles, like every module row; the three dots or a right click open it downwards
  auto toggleOpen = [&] { g_searchOpenId = open ? "" : m.id; open = !open; };
  if (ImGui::InvisibleButton("##row", { w - dotsW - extras, kSearchRow }, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight)) {
    if (ImGui::GetIO().MouseReleased[ImGuiMouseButton_Right]) toggleOpen();
    else { client().setModuleEnabled(&m, !on); on = m.enabled.load(); }
  }
  bool hov = ImGui::IsItemHovered();
  ImGui::SetCursorScreenPos({ r.x + w - dotsW, r.y });
  if (ImGui::InvisibleButton("##dots", { dotsW, kSearchRow })) toggleOpen();
  bool dotsHot = ImGui::IsItemHovered();
  if (on) dl->AddRectFilled(r, { r.x + w, r.y + kSearchRow }, imc(kAccentBg));
  else if (hov || dotsHot || open) dl->AddRectFilled(r, { r.x + w, r.y + kSearchRow }, imc(kHover));
  float right = r.x + w - dotsW;
  if (open && g_searchOpenId == m.id && chipW > 0.f) {
    ImGui::PushFont(g_fSmall);
    rowBind(m, bindId, right, r.y, kSearchRow);
    ImGui::PopFont();
    right -= chipW + 4.f;
    ImVec2 sp{ right - starW, r.y + (kSearchRow - starW) * 0.5f };
    ImGui::SetCursorScreenPos(sp);
    if (ImGui::InvisibleButton("##star", { starW, starW })) { m.favorite = !m.favorite; client().scheduleSave(); }
    bool starHot = ImGui::IsItemHovered();
    starShape(dl, { sp.x + starW * 0.5f, sp.y + starW * 0.5f }, 8.f, m.favorite ? 0xFFFFFFFF : starHot ? kText : kTextDim, m.favorite);
    if (starHot) tooltip(m.favorite ? "Remove from Favorites" : "Add to Favorites");
    right -= starW;
  } else if (m.bindKey) {
    std::string key = keys::name(m.bindKey);
    float kw = textW(g_fTiny, key.c_str()) + 12.f, kh = 22.f, ky = r.y + (kSearchRow - kh) * 0.5f;
    dl->AddRectFilled({ right - 4.f - kw, ky }, { right - 4.f, ky + kh }, imc(kField), 4.f);
    text(dl, g_fTiny, { right - 4.f - kw + 6.f, midY(g_fTiny, ky, kh) }, kTextDim, key.c_str());
    right -= kw + 10.f;
  }
  text(dl, g_fMain, { r.x + 16.f, midY(g_fMain, r.y, kSearchRow) }, on || hov || open ? 0xFFFFFFFF : kText, fit(g_fMain, shownName(m), right - r.x - 20.f).c_str());
  kebab(dl, { r.x + w - dotsW * 0.5f, r.y + kSearchRow * 0.5f }, dotsHot || open ? kText : kTextDim);
  rowEnd(r, w, kSearchRow);
  if (open) {
    ImVec2 g{ r.x + 14.f, r.y + kSearchRow + 4.f };
    ImGui::SetCursorScreenPos(g);
    ImGui::BeginGroup();
    moduleSettingRows(m, w - 28.f);
    if (m.settings.empty()) {
      ImGui::PushFont(g_fSmall);
      ImGui::TextDisabled("No settings");
      ImGui::PopFont();
    }
    ImGui::EndGroup();
    ImGui::SetCursorScreenPos({ r.x, ImGui::GetItemRectMax().y + 8.f });
    ImGui::Dummy({ w, 1.f });
  }
  ImGui::PopID();
}

static void drawSearchPill() {
  const ImVec2 disp = ImGui::GetIO().DisplaySize;
  std::string q = lower(g_search);
  std::vector<Module*> found = searchFind(q);

  // the rest of the best match, if it starts with what was typed
  g_completion.clear();
  if (!found.empty()) {
    std::string name = shownName(*found[0]);
    if (lower(name).rfind(q, 0) == 0 && name.size() > q.size()) g_completion = name;
  }

  // in Quality of Life the same text filters the cards instead
  const bool drop = !g_qol && !q.empty();
  if (q.empty()) g_searchOpenId.clear();
  bool anyOpen = false;
  for (Module* m : found) anyOpen |= m->id == g_searchOpenId;
  // eight rows at most, until settings are open: then as tall as they need, up to the screen's edge
  float listH = !drop ? 0.f : found.empty() ? 44.f
              : anyOpen ? g_searchContentH : std::min((int)found.size(), kSearchMaxRows) * kSearchRow;
  listH = std::min(listH, std::max(kSearchRow, disp.y - kPillY - kPillH - 12.f));
  ImGui::SetNextWindowPos({ (disp.x - kPillW) * 0.5f, kPillY }, ImGuiCond_Always);
  ImGui::SetNextWindowSize({ kPillW, kPillH + listH }, ImGuiCond_Always);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, cv(drop ? kSideBg : kSideHead));
  ImGui::Begin("##sidepill", nullptr, kBareWindow | ImGuiWindowFlags_NoFocusOnAppearing);
  static bool wasDrop = false;
  if (drop && !wasDrop) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow()); // over the open panels
  wasDrop = drop;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p0 = ImGui::GetWindowPos();
  if (sideIconButton("##qol", ISwitch, { p0.x + 8.f, p0.y + (kPillH - 28.f) * 0.5f }, 28.f, g_qol, g_qol ? "Back to the menu" : "Quality of Life: game settings, and drag your HUD")) {
    g_qol = !g_qol;
    g_search[0] = 0;
  }
  dl->AddLine({ p0.x + 42.f, p0.y + 12.f }, { p0.x + 42.f, p0.y + kPillH - 12.f }, imc(kOutline), 1.f);

  const float inputX = p0.x + 46.f, inputPad = 6.f, closeW = 30.f;
  const float chipW = 36.f, inputR = p0.x + kPillW - closeW - (g_completion.empty() ? 0.f : chipW + 4.f);
  ImGui::PushFont(g_fMain);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { inputPad, 4.f });
  ImGui::PushStyleColor(ImGuiCol_FrameBg, 0u);
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, 0u);
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, 0u);
  float inputY = p0.y + (kPillH - (g_fMain->FontSize + 8.f)) * 0.5f;
  ImGui::SetCursorScreenPos({ inputX, inputY });
  ImGui::SetNextItemWidth(inputR - inputX);
  ImGui::InputTextWithHint("##search", g_qol ? "Search mods" : "search", g_search, sizeof(g_search), ImGuiInputTextFlags_CallbackCompletion, searchComplete);
  ImGui::PopStyleColor(3);
  ImGui::PopStyleVar();
  ImGui::PopFont();

  if (!g_completion.empty()) {
    float typedW = textW(g_fMain, g_search), gx = inputX + inputPad + typedW;
    std::string ghost = fit(g_fMain, g_completion.substr(strlen(g_search)), std::max(1.f, inputR - inputPad - gx));
    text(dl, g_fMain, { gx, inputY + 4.f }, kTextFaint, ghost.c_str());
    float cx = p0.x + kPillW - closeW - chipW, cy = p0.y + (kPillH - 22.f) * 0.5f;
    dl->AddRectFilled({ cx, cy }, { cx + chipW - 2.f, cy + 22.f }, imc(kFieldHot), 5.f);
    float tw = textW(g_fTiny, "tab");
    text(dl, g_fTiny, { cx + (chipW - 2.f - tw) * 0.5f, midY(g_fTiny, cy, 22.f) }, kText, "tab");
  }

  if (q.empty()) {
    sideIcon(dl, ISearch, { p0.x + kPillW - 18.f, p0.y + kPillH * 0.5f }, kTextDim);
  } else if (crossButton("##clear", { p0.x + kPillW - closeW + 3.f, p0.y + (kPillH - 24.f) * 0.5f }, 24.f)) {
    g_search[0] = 0;
    ImGui::ClearActiveID(); // or the box puts the text back
  }

  if (drop) {
    hairline(dl, { p0.x, p0.y + kPillH - 0.5f }, { p0.x + kPillW, p0.y + kPillH - 0.5f });
    ImGui::SetCursorScreenPos({ p0.x, p0.y + kPillH });
    ImGui::BeginChild("##results", { kPillW, listH });
    float w = ImGui::GetContentRegionAvail().x;
    if (found.empty()) {
      ImVec2 r = ImGui::GetCursorScreenPos();
      text(ImGui::GetWindowDrawList(), g_fSmall, { r.x + 16.f, midY(g_fSmall, r.y, 44.f) }, kTextFaint, "No modules found");
    }
    for (Module* m : found) searchRow(*m, w);
    g_searchContentH = std::max(kSearchRow, ImGui::GetCursorPosY());
    ImGui::EndChild();
  }
  ImGui::End();

  // Close Grinch from the search bar.
  if (client().shutdownAvailable.load()) {
    ImGui::SetNextWindowPos({ (disp.x + kPillW) * 0.5f + kPillGap, kPillY }, ImGuiCond_Always);
    ImGui::SetNextWindowSize({ kPillH, kPillH }, ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, cv(kSideHead));
    ImGui::Begin("##sidedestruct", nullptr, kBareWindow | ImGuiWindowFlags_NoFocusOnAppearing);
    ImVec2 d0 = ImGui::GetWindowPos();
    shutdownButton(ImGui::GetWindowDrawList(), { d0.x + (kPillH - 24.f) * 0.5f, d0.y + (kPillH - 24.f) * 0.5f });
    ImGui::End();
    ImGui::PopStyleColor();
  }
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
}

// An outlined button with a drawn icon, as wide as asked.
static bool outlineButton(const char* label, int icon, ImVec2 p, float w, float h, const char* tip) {
  ImGui::SetCursorScreenPos(p);
  bool clicked = ImGui::InvisibleButton(label, { w, h });
  bool hov = ImGui::IsItemHovered();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (hov) dl->AddRectFilled(p, { p.x + w, p.y + h }, imc(kHover), kRound);
  dl->AddRect(p, { p.x + w, p.y + h }, imc(hov ? 0x40FFFFFF : kOutline), kRound);
  float tw = textW(g_fTiny, label), x = p.x + (w - tw - 18.f) * 0.5f, my = p.y + h * 0.5f;
  ImU32 col = imc(hov ? 0xFFFFFFFF : kText);
  if (icon == 0) { // plus
    dl->AddCircleFilled({ x + 6.f, my }, 6.5f, col, 18);
    ImU32 bg = imc(kSideBg);
    dl->AddLine({ x + 3.f, my }, { x + 9.f, my }, bg, 1.6f);
    dl->AddLine({ x + 6.f, my - 3.f }, { x + 6.f, my + 3.f }, bg, 1.6f);
  } else { // into a tray
    dl->AddLine({ x + 6.f, my - 6.f }, { x + 6.f, my + 2.f }, col, 1.6f);
    ImVec2 head[3] = { { x + 2.5f, my - 1.5f }, { x + 6.f, my + 2.f }, { x + 9.5f, my - 1.5f } };
    dl->AddPolyline(head, 3, col, 0, 1.6f);
    dl->AddLine({ x, my + 6.f }, { x + 12.f, my + 6.f }, col, 1.6f);
  }
  text(dl, g_fTiny, { x + 18.f, midY(g_fTiny, p.y, h) }, hov ? 0xFFFFFFFF : kText, label);
  if (hov && tip) tooltip(tip);
  return clicked;
}

static void profilesBody(float w) {
  ImGui::PushFont(g_fSmall);
  ImVec2 p = ImGui::GetCursorScreenPos();
  const float gap = 8.f, bw = (w - gap) * 0.5f, bh = 34.f;
  // no tooltip once the name box is up: it would sit right on top of it
  if (outlineButton("CREATE NEW", 0, p, bw, bh, g_newProfile ? nullptr : "Save the current settings as a new profile")) {
    g_newProfile = !g_newProfile;
    g_newProfileFocus = g_newProfile;
  }
  if (outlineButton("SAVE", 1, { p.x + bw + gap, p.y }, bw, bh, ("Save the current settings to " + client().currentConfig).c_str()))
    client().saveConfig(client().currentConfig);
  rowEnd(p, w, bh + 10.f);

  if (g_newProfile) {
    static char name[64] = "";
    ImVec2 r = ImGui::GetCursorScreenPos();
    const float addW = 52.f;
    ImGui::SetNextItemWidth(w - addW - 6.f);
    if (g_newProfileFocus) { ImGui::SetKeyboardFocusHere(); g_newProfileFocus = false; }
    bool add = ImGui::InputTextWithHint("##cn", "Profile name", name, sizeof(name), ImGuiInputTextFlags_EnterReturnsTrue);
    float fh = ImGui::GetItemRectSize().y;
    add |= flatButton("Add", { r.x + w - addW, r.y }, fh, addW);
    if (add && !trim(name).empty()) {
      std::string n = trim(name);
      client().saveConfig(n);
      client().currentConfig = n;
      name[0] = 0;
      g_newProfile = false;
    }
    rowEnd(r, w, fh + 10.f);
  }

  ImDrawList* dl = ImGui::GetWindowDrawList();
  for (auto& cn : client().listConfigs()) {
    ImGui::PushID(cn.c_str());
    ImVec2 r = ImGui::GetCursorScreenPos();
    const float h = 36.f, menuW = 30.f;
    bool active = cn == client().currentConfig;
    if (ImGui::InvisibleButton("##load", { w - menuW, h }) && !active)
      selectProfile(cn);
    bool hov = ImGui::IsItemHovered();
    ImGui::SetCursorScreenPos({ r.x + w - menuW, r.y });
    if (ImGui::InvisibleButton("##menu", { menuW, h })) ImGui::OpenPopup("##profile");
    bool menuHov = ImGui::IsItemHovered();
    if (active) dl->AddRectFilled(r, { r.x + w, r.y + h }, imc(kPill), kRound);
    else if (hov || menuHov) dl->AddRectFilled(r, { r.x + w, r.y + h }, imc(kHover), kRound);
    bool cut = false;
    std::string shown = fit(g_fSmall, cn, w - menuW - 14.f, &cut);
    text(dl, g_fSmall, { r.x + 12.f, midY(g_fSmall, r.y, h) }, active ? kPillText : kText, shown.c_str());
    if (cut && hov) tooltip(cn.c_str());
    uint32_t dots = active ? kPillText : menuHov ? kText : kTextFaint;
    for (int d = -1; d <= 1; d++) dl->AddCircleFilled({ r.x + w - menuW * 0.5f, r.y + h * 0.5f + d * 5.f }, 1.7f, imc(dots), 10);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 8.f, 6.f });
    if (ImGui::BeginPopup("##profile")) {
      if (ImGui::Selectable("Save over this")) client().saveConfig(cn);
      // the loaded one would come straight back with the next save
      if (ImGui::Selectable("Delete", false, active ? ImGuiSelectableFlags_Disabled : 0)) client().deleteConfig(cn);
      ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    rowEnd(r, w, h + 2.f);
    ImGui::PopID();
  }
  ImGui::PopFont();
}

// Friends: type a username, or middle-click someone in game (its setting, behind the panel's gear).
// Online = in this server's player list.
static void friendsBody(float w) {
  static char buf[64] = "";
  ImGui::PushFont(g_fSmall);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = 38.f;
  dl->AddRectFilled(p, { p.x + w, p.y + h }, imc(kSideHead), kRound);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, 0u);
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, 0u);
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, 0u);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { 10.f, 4.f });
  ImGui::SetCursorScreenPos({ p.x, p.y + (h - (g_fSmall->FontSize + 8.f)) * 0.5f });
  ImGui::SetNextItemWidth(w - 36.f);
  bool add = ImGui::InputTextWithHint("##name", "Minecraft username", buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(3);
  ImVec2 plus{ p.x + w - 34.f, p.y + 4.f };
  ImGui::SetCursorScreenPos(plus);
  add |= ImGui::InvisibleButton("##add", { 30.f, 30.f });
  bool plusHot = ImGui::IsItemHovered();
  ImVec2 pc{ plus.x + 15.f, plus.y + 15.f };
  dl->AddCircleFilled(pc, 9.f, imc(plusHot ? 0xFFFFFFFF : kText), 20);
  dl->AddLine({ pc.x - 4.5f, pc.y }, { pc.x + 4.5f, pc.y }, imc(kSideHead), 2.f);
  dl->AddLine({ pc.x, pc.y - 4.5f }, { pc.x, pc.y + 4.5f }, imc(kSideHead), 2.f);
  if (add && !trim(buf).empty()) { friends.add(trim(buf)); friends.save(); buf[0] = 0; }
  rowEnd(p, w, h + 8.f);

  std::vector<std::string> names = friends.snapshot();
  const auto& online = client().snap().playerNames;
  auto isOn = [&](const std::string& n) {
    std::string ln = lower(n);
    for (auto& o : online) if (lower(o) == ln) return true;
    return false;
  };
  std::stable_sort(names.begin(), names.end(), [&](const std::string& a, const std::string& b) { return isOn(a) && !isOn(b); });
  if (names.empty()) {
    ImVec2 r = ImGui::GetCursorScreenPos();
    text(dl, g_fSmall, { r.x + 4.f, r.y + 6.f }, kTextFaint, "No friends added yet");
    rowEnd(r, w, 32.f);
  }
  for (auto& n : names) {
    ImGui::PushID(n.c_str());
    ImVec2 r = ImGui::GetCursorScreenPos();
    const float rh = 36.f;
    bool on = isOn(n);
    dl->AddRectFilled(r, { r.x + w, r.y + rh }, imc(kField), kRound);
    ImVec2 dot{ r.x + 16.f, r.y + rh * 0.5f };
    if (on) dl->AddCircleFilled(dot, 5.f, imc(0xFF1FA67Au), 16);
    else dl->AddCircle(dot, 4.5f, imc(kTextDim), 16, 1.3f);
    text(dl, g_fSmall, { r.x + 30.f, midY(g_fSmall, r.y, rh) }, on ? kText : kTextFaint, fit(g_fSmall, n, w - 60.f).c_str());
    if (crossButton("##rm", { r.x + w - 28.f, r.y + 8.f }, 20.f)) { friends.remove(n); friends.save(); }
    rowEnd(r, w, rh + 4.f);
    ImGui::PopID();
  }
  ImGui::PopFont();
  if (g_friendSettings)
    if (Module* fm = client().mm().byId("friends")) {
      g_expanded["friends"] = true;
      ImGui::Dummy({ w, 4.f });
      clickRow(fm, kPanelRow);
    }
}

// The GUI Theme hue: a rainbow in segments, with a ring on the current color.
static void hueSlider(float w) {
  Module* o = client().mm().byId("options");
  Setting* hue = o ? o->find("options-gui-hue") : nullptr;
  if (!hue) return;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = 22.f, y = p.y + h * 0.5f;
  ImGui::InvisibleButton("##hue", { w, h });
  if (ImGui::IsItemActive()) {
    hue->f = std::clamp((ImGui::GetIO().MousePos.x - p.x) / w, 0.f, 1.f) * 360.f;
    client().scheduleSave();
  }
  const int segs = 8;
  const float gap = 2.f, sw = (w - gap * (segs - 1)) / segs;
  for (int i = 0; i < segs; i++) {
    float x = p.x + i * (sw + gap);
    dl->AddRectFilled({ x, y - 1.5f }, { x + sw, y + 1.5f }, imc(theme::hueColor((i + 0.5f) * 360.f / segs)), 1.5f);
  }
  ImVec2 knob{ p.x + w * hue->f / 360.f, y };
  dl->AddCircleFilled(knob, 7.f, imc(kSideBg), 20);
  dl->AddCircle(knob, 6.5f, imc(theme::hueColor(hue->f)), 20, 2.5f);
}

// What's behind the menu: three side-by-side choices, and the strength when it's the blur.
static void backgroundControls(float w) {
  Module* o = client().mm().byId("options");
  Setting* bg = o ? o->find("options-menu-background") : nullptr;
  if (!bg) return;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 t = ImGui::GetCursorScreenPos();
  text(dl, g_fMain, { t.x + 8.f, midY(g_fMain, t.y, 30.f) }, kText, "Background");
  rowEnd(t, w, 30.f);
  ImVec2 r = ImGui::GetCursorScreenPos();
  const int n = (int)bg->options.size();
  const float x0 = r.x + 8.f, gap = 4.f, h = 30.f, bw = (w - 16.f - gap * (n - 1)) / n;
  for (int i = 0; i < n; i++) {
    ImGui::PushID(i);
    ImVec2 p{ x0 + i * (bw + gap), r.y };
    ImGui::SetCursorScreenPos(p);
    if (ImGui::InvisibleButton("##bg", { bw, h })) { bg->i = i; client().scheduleSave(); }
    bool hov = ImGui::IsItemHovered(), sel = bg->i == i;
    dl->AddRectFilled(p, { p.x + bw, p.y + h }, imc(sel ? kPill : hov ? kFieldHot : kField), kRound);
    const char* label = bg->options[i].c_str();
    text(dl, g_fTiny, { p.x + (bw - textW(g_fTiny, label)) * 0.5f, midY(g_fTiny, p.y, h) }, sel ? kPillText : kText, label);
    ImGui::PopID();
  }
  rowEnd(r, w, h + 6.f);
  if (bg->options[bg->i] == "Blur")
    if (Setting* s = o->find("options-menu-blur")) {
      ImVec2 b = ImGui::GetCursorScreenPos();
      ImGui::SetCursorScreenPos({ b.x + 8.f, b.y });
      settingControl(*o, *s, w - 16.f);
    }
}

// Rows into each Options-category module, then the GUI's own: theme and menu key.
static void settingsBody(float w) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (!g_settingsPage.empty()) {
    if (Module* m = client().mm().byId(g_settingsPage.c_str())) {
      g_expanded[m->id] = true;
      clickRow(m, kPanelRow);
    }
    return;
  }
  for (auto& m : client().mm().modules) {
    if (m->category != Category::Options || m->id == "friends") continue;
    ImGui::PushID(m->id.c_str());
    ImVec2 r = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##page", { w, 38.f })) g_settingsPage = m->id;
    bool hov = ImGui::IsItemHovered();
    if (hov) dl->AddRectFilled(r, { r.x + w, r.y + 38.f }, imc(kHover), kRound);
    text(dl, g_fMain, { r.x + 8.f, midY(g_fMain, r.y, 38.f) }, hov ? 0xFFFFFFFF : kText, m->name.c_str());
    chevron(dl, { r.x + w - 14.f, r.y + 19.f }, false, hov ? kText : kTextFaint);
    ImGui::PopID();
  }
  ImGui::Dummy({ w, 6.f });
  ImVec2 t = ImGui::GetCursorScreenPos();
  text(dl, g_fMain, { t.x + 8.f, midY(g_fMain, t.y, 30.f) }, kText, "GUI Theme");
  dl->AddRectFilled({ t.x + w - 22.f, t.y + 8.f }, { t.x + w - 8.f, t.y + 22.f }, imc(kAccent), 3.f);
  rowEnd(t, w, 30.f);
  ImVec2 s = ImGui::GetCursorScreenPos();
  ImGui::SetCursorScreenPos({ s.x + 8.f, s.y });
  hueSlider(w - 16.f);
  ImGui::SetCursorScreenPos({ s.x, s.y + 26.f });
  ImVec2 b = ImGui::GetCursorScreenPos();
  text(dl, g_fMain, { b.x + 8.f, midY(g_fMain, b.y, 38.f) }, kText, "Rebind GUI");
  ImGui::PushFont(g_fSmall);
  int key = client().menuKey; // never none: there would be no way back to this menu
  keyChip("menukey", &key, b.x + w - 8.f, b.y, 38.f);
  if (key && key != client().menuKey) { client().menuKey = key; client().scheduleSave(); }
  ImGui::PopFont();
  rowEnd(b, w, 38.f);
  if (client().menuBackdropControl.load()) backgroundControls(w);
}

// The toggles for everything that can sit on screen.
static void overlaysBody(float w) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  for (auto& h : kHudElements) {
    Module* m = client().mm().byId(h.id);
    if (!m) continue;
    ImGui::PushID(h.id);
    ImVec2 r = ImGui::GetCursorScreenPos();
    const float rh = 40.f;
    bool on = m->enabled.load();
    if (ImGui::InvisibleButton("##ov", { w, rh })) { client().setModuleEnabled(m, !on); on = m->enabled.load(); }
    bool hov = ImGui::IsItemHovered();
    if (hov) dl->AddRectFilled(r, { r.x + w, r.y + rh }, imc(kHover), kRound);
    sideIcon(dl, h.icon, { r.x + 16.f, r.y + rh * 0.5f }, on ? kText : kTextDim);
    text(dl, g_fMain, { r.x + 36.f, midY(g_fMain, r.y, rh) }, on ? kText : kTextDim, h.label);
    drawSwitch(dl, { r.x + w - kSwitch.x - 6.f, r.y + (rh - kSwitch.y) * 0.5f }, h.id, on);
    ImGui::PopID();
  }
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::PushFont(g_fSmall);
  text(dl, g_fSmall, { p.x + 6.f, p.y + 8.f }, kTextFaint, "Drag them in Quality of Life");
  ImGui::PopFont();
  rowEnd(p, w, 34.f);
}

static void sidePanelBody(int i) {
  float w = ImGui::GetContentRegionAvail().x;
  if (i == PProfiles) { profilesBody(w); return; }
  if (i == PFriends) { friendsBody(w); return; }
  if (i == POverlays) { overlaysBody(w); return; }
  if (i == POptions) { settingsBody(w); return; }
  if (const char* own = sideOwnModule(i)) {
    if (Module* m = client().mm().byId(own)) clickRow(m, kPanelRow);
    return;
  }
  if (i == PFavorites) {
    bool anyFav = false;
    for (auto& m : client().mm().modules) {
      if (!m->favorite) continue;
      anyFav = true;
      ImGui::PushID(m->id.c_str());
      clickRow(m.get(), kPanelRow);
      ImGui::PopID();
    }
    if (!anyFav) {
      ImVec2 p = ImGui::GetCursorScreenPos();
      ImGui::PushFont(g_fSmall);
      text(ImGui::GetWindowDrawList(), g_fSmall, { p.x + 8.f, p.y + 6.f }, kTextFaint, "Star a module in its settings");
      ImGui::PopFont();
      rowEnd(p, w, 32.f);
    }
    return;
  }
  for (auto& m : client().mm().modules) {
    if (m->category != (Category)i || m->id == "friends" || m->id == "macros") continue;
    ImGui::PushID(m->id.c_str());
    clickRow(m.get(), kPanelRow);
    ImGui::PopID();
  }
}

static void drawSidePanel(int i) {
  SideState& sp = g_side[i];
  ImGuiIO& io = ImGui::GetIO();
  const ImVec2 disp = io.DisplaySize;
  sp.pos.x = std::clamp(sp.pos.x, 4.f, std::max(4.f, disp.x - kSideW - 4.f));
  sp.pos.y = std::clamp(sp.pos.y, 4.f, std::max(4.f, disp.y - kPanelHead - 4.f));
  float maxH = std::max(kPanelHead + 60.f, disp.y - sp.pos.y - 12.f);
  float h = sp.collapsed ? kPanelHead : std::min(sp.contentH + kPanelHead + kPanelPad * 2.f, maxH);

  char wname[32];
  snprintf(wname, sizeof(wname), "##side%d", i);
  ImGui::SetNextWindowPos(sp.pos, ImGuiCond_Always);
  ImGui::SetNextWindowSize({ kSideW, h }, ImGuiCond_Always);
  ImGui::Begin(wname, nullptr, kBareWindow | ImGuiWindowFlags_NoFocusOnAppearing);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p0 = ImGui::GetWindowPos(), p1{ p0.x + kSideW, p0.y + h };

  // title: drag to move, click to collapse. Buttons of its own sit either side of that area.
  bool settingsPage = i == POptions && !g_settingsPage.empty();
  const float leftKeep = settingsPage ? 36.f : 0.f, rightKeep = i == PFriends ? 72.f : 0.f;
  ImGui::SetCursorScreenPos({ p0.x + leftKeep, p0.y });
  ImGui::InvisibleButton("##hdr", { kSideW - leftKeep - rightKeep, kPanelHead });
  bool hot = ImGui::IsItemHovered();
  if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4.f)) {
    sp.dragging = true;
    sp.pos.x = std::clamp(sp.pos.x + io.MouseDelta.x, 4.f, std::max(4.f, disp.x - kSideW - 4.f));
    sp.pos.y = std::clamp(sp.pos.y + io.MouseDelta.y, 4.f, std::max(4.f, disp.y - kPanelHead - 4.f));
  }
  if (ImGui::IsItemDeactivated()) {
    if (!sp.dragging) sp.collapsed = !sp.collapsed;
    sp.dragging = false;
  }
  if (settingsPage) {
    if (sideIconButton("##back", IBack, { p0.x + 8.f, p0.y + (kPanelHead - 28.f) * 0.5f }, 28.f, false, "Back")) g_settingsPage.clear();
  } else {
    sideIcon(dl, kSideIcons[i], { p0.x + 24.f, p0.y + kPanelHead * 0.5f }, kText);
  }
  Module* page = i == POptions && !g_settingsPage.empty() ? client().mm().byId(g_settingsPage.c_str()) : nullptr;
  text(dl, g_fBold, { p0.x + 42.f, midY(g_fBold, p0.y, kPanelHead) }, kText, page ? page->name.c_str() : kSideNames[i]);
  ImVec2 cc{ p1.x - 20.f, p0.y + kPanelHead * 0.5f };
  if (i == PFriends) { // the chevron gets its own button beside the gear
    if (sideIconButton("##fgear", IGear, { p1.x - 68.f, p0.y + (kPanelHead - 28.f) * 0.5f }, 28.f, g_friendSettings, "Friends settings")) g_friendSettings = !g_friendSettings;
    ImGui::SetCursorScreenPos({ p1.x - 36.f, p0.y });
    if (ImGui::InvisibleButton("##fcol", { 36.f, kPanelHead })) sp.collapsed = !sp.collapsed;
    hot = ImGui::IsItemHovered();
  }
  if (sp.collapsed) chevron(dl, cc, true, hot ? kText : kTextFaint);
  else chevronUp(dl, cc, hot ? kText : kTextFaint);

  if (!sp.collapsed) {
    hairline(dl, { p0.x, p0.y + kPanelHead - 0.5f }, { p1.x, p0.y + kPanelHead - 0.5f });
    ImGui::SetCursorScreenPos({ p0.x + kPanelPad, p0.y + kPanelHead + kPanelPad });
    ImGui::BeginChild("##body", { kSideW - kPanelPad * 2.f, h - kPanelHead - kPanelPad * 2.f }, ImGuiChildFlags_None, 0);
    sidePanelBody(i);
    sp.contentH = std::max(30.f, ImGui::GetCursorPosY()); // drives next frame's window height
    ImGui::EndChild();
  }
  ImGui::End();
}

// A module's own settings, from its three dots: the popup under a card or a HUD element's title.
static void modulePopup(Module& m) {
  ImGui::SetNextWindowSizeConstraints({ 280.f, 0.f }, { 280.f, 460.f });
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 10.f, 8.f });
  if (ImGui::BeginPopup("##modsettings")) {
    ImGui::PushFont(g_fBold);
    ImGui::TextUnformatted(shownName(m).c_str());
    ImGui::PopFont();
    ImGui::Dummy({ 1.f, 4.f });
    moduleSettings(m, ImGui::GetContentRegionAvail().x);
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar();
}

static void kebab(ImDrawList* dl, ImVec2 c, uint32_t col) {
  for (int d = -1; d <= 1; d++) dl->AddCircleFilled({ c.x, c.y + d * 5.f }, 1.7f, imc(col), 10);
}

// ---------------------------------------------------------------- Quality of Life
static constexpr float kCardW = 196.f, kCardH = 132.f, kCardGap = 8.f, kQolTop = 96.f;

static void qolCard(Module& m, float w) {
  ImGui::PushID(m.id.c_str());
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  bool on = m.enabled.load();
  const float dotsW = 26.f;
  // the card toggles, the three dots open its settings
  ImGui::SetCursorScreenPos({ p.x, p.y });
  if (ImGui::InvisibleButton("##card", { w - dotsW, kCardH })) { client().setModuleEnabled(&m, !on); on = m.enabled.load(); }
  bool hot = ImGui::IsItemHovered();
  ImGui::SetCursorScreenPos({ p.x + w - dotsW, p.y });
  if (ImGui::InvisibleButton("##dots", { dotsW, kCardH })) ImGui::OpenPopup("##modsettings");
  bool dotsHot = ImGui::IsItemHovered();
  dl->AddRectFilled(p, { p.x + w, p.y + kCardH }, imc(on ? 0xFF2A2A2C : hot || dotsHot ? 0xFF242426 : 0xFF202022), kRound);
  const HudElement* he = hudElement(m.id);
  SideIcon icon = he ? he->icon : m.category == Category::Combat ? ICombat : m.category == Category::Movement ? IMovement
                : m.category == Category::Utility ? IUtility : m.category == Category::Options ? IGear : IVisual;
  sideIcon(dl, icon, { p.x + 26.f, p.y + 26.f }, on ? 0xFFFFFFFF : kTextFaint);
  if (m.favorite) starShape(dl, { p.x + 48.f, p.y + 26.f }, 5.f, kAccent, true);
  drawSwitch(dl, { p.x + w - kSwitch.x - 28.f, p.y + 18.f }, m.id.c_str(), on);
  kebab(dl, { p.x + w - 14.f, p.y + 26.f }, dotsHot ? kText : kTextDim);
  std::string name = fit(g_fMain, shownName(m), w - 34.f);
  text(dl, g_fMain, { p.x + 18.f, p.y + kCardH - g_fMain->FontSize - 16.f }, on ? 0xFFFFFFFF : kTextDim, name.c_str());
  if (hot && !m.desc.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay)) tooltip(m.desc.c_str());
  modulePopup(m);
  ImGui::PopID();
}

static void drawQolGrid(const std::string& q) {
  ImGuiIO& io = ImGui::GetIO();
  const ImVec2 disp = io.DisplaySize;
  const float W = std::min(4 * kCardW + 3 * kCardGap + 32.f, disp.x - 16.f);
  const float H = g_qolMin ? 48.f : std::min(470.f, disp.y - 80.f);
  if (g_qolPos.x < 0.f) g_qolPos = { (disp.x - W) * 0.5f, 72.f };
  g_qolPos.x = std::clamp(g_qolPos.x, 4.f, std::max(4.f, disp.x - W - 4.f));
  g_qolPos.y = std::clamp(g_qolPos.y, 4.f, std::max(4.f, disp.y - 48.f));
  ImGui::SetNextWindowPos(g_qolPos, ImGuiCond_Always);
  ImGui::SetNextWindowSize({ W, H }, ImGuiCond_Always);
  ImGui::Begin("##qolgrid", nullptr, kBareWindow | ImGuiWindowFlags_NoFocusOnAppearing);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p0 = ImGui::GetWindowPos(), p1{ p0.x + W, p0.y + H };

  // top bar: drag it to move the grid, it hides nothing you want to place
  ImGui::SetCursorScreenPos(p0);
  ImGui::InvisibleButton("##qoldrag", { W - 92.f, 48.f });
  if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.f)) {
    g_qolPos.x += io.MouseDelta.x;
    g_qolPos.y += io.MouseDelta.y;
  }
  sideIcon(dl, IOverlays, { p0.x + 26.f, p0.y + 24.f }, 0xFFFFFFFF);
  if (g_qolMin) text(dl, g_fBold, { p0.x + 46.f, midY(g_fBold, p0.y, 48.f) }, kText, "Quality of Life");
  if (sideIconButton("##qolgear", IGear, { p1.x - 84.f, p0.y + 10.f }, 28.f, g_side[POptions].open, "Settings")) sideToggle(POptions);
  ImVec2 fold{ p1.x - 48.f, p0.y + 10.f };
  ImGui::SetCursorScreenPos(fold);
  if (ImGui::InvisibleButton("##qolfold", { 28.f, 28.f })) g_qolMin = !g_qolMin;
  bool foldHot = ImGui::IsItemHovered();
  if (foldHot) {
    dl->AddRectFilled(fold, { fold.x + 28.f, fold.y + 28.f }, imc(kFieldHot), kRound);
    tooltip(g_qolMin ? "Show the mods" : "Fold up, to place your HUD");
  }
  ImVec2 fc{ fold.x + 14.f, fold.y + 14.f };
  if (g_qolMin) chevron(dl, fc, true, foldHot ? kText : kTextDim);
  else chevronUp(dl, fc, foldHot ? kText : kTextDim);
  if (g_qolMin) { ImGui::End(); return; }

  // tabs
  static const char* kTabs[] = { "FAVORITE", "ALL", "HUD", "GAME" };
  float tx = p0.x + 18.f, ty = p0.y + 52.f;
  for (int i = 0; i < 4; i++) {
    float tw = textW(g_fSmall, kTabs[i]);
    ImGui::SetCursorScreenPos({ tx, ty });
    if (ImGui::InvisibleButton(kTabs[i], { tw + 4.f, 30.f })) g_qolTab = i;
    bool hov = ImGui::IsItemHovered(), sel = g_qolTab == i;
    text(dl, g_fSmall, { tx + 2.f, midY(g_fSmall, ty, 30.f) }, sel || hov ? kText : kTextDim, kTabs[i]);
    if (sel) for (float dx = 0.f; dx < tw; dx += 4.f) // a dotted line under the open tab
      dl->AddLine({ tx + 2.f + dx, ty + 25.f }, { tx + 2.f + std::min(dx + 2.5f, tw), ty + 25.f }, imc(kAccent), 1.2f);
    tx += tw + 26.f;
  }

  // cards
  std::vector<Module*> list;
  auto addId = [&](const char* id) { if (Module* m = client().mm().byId(id)) list.push_back(m); };
  if (g_qolTab == 0) { for (auto& m : client().mm().modules) if (m->favorite) list.push_back(m.get()); }
  if (g_qolTab == 1 || g_qolTab == 2) for (auto& h : kHudElements) addId(h.id);
  if (g_qolTab == 1 || g_qolTab == 3) for (const char* id : kQolGame) addId(id);
  list.erase(std::remove_if(list.begin(), list.end(), [&](Module* m) { return !q.empty() && !searchMatches(*m, q) && !contains(lower(shownName(*m)), q); }), list.end());

  ImGui::SetCursorScreenPos({ p0.x + 12.f, p0.y + kQolTop - 8.f });
  ImGui::BeginChild("##cards", { W - 20.f, H - kQolTop });
  float avail = ImGui::GetContentRegionAvail().x - 4.f;
  int cols = std::max(1, (int)((avail + kCardGap) / (kCardW + kCardGap)));
  float cw = (avail - (cols - 1) * kCardGap) / cols;
  ImVec2 c0 = ImGui::GetCursorScreenPos();
  for (int i = 0; i < (int)list.size(); i++) {
    ImGui::SetCursorScreenPos({ c0.x + (i % cols) * (cw + kCardGap), c0.y + (i / cols) * (kCardH + kCardGap) });
    qolCard(*list[i], cw);
  }
  int rows = ((int)list.size() + cols - 1) / cols;
  ImGui::SetCursorScreenPos({ c0.x, c0.y + rows * (kCardH + kCardGap) });
  if (list.empty()) {
    ImGui::PushFont(g_fSmall);
    const char* none = g_qolTab == 0 && q.empty() ? "Star a module in its settings to see it here" : "No mods found";
    text(ImGui::GetWindowDrawList(), g_fSmall, { c0.x + 8.f, c0.y + 12.f }, kTextFaint, none);
    ImGui::PopFont();
  }
  ImGui::Dummy({ 1.f, 4.f });
  ImGui::EndChild();
  ImGui::End();
}

// Handles on the HUD: only here can it be moved. Each element reports where it was drawn.
static constexpr float kHudBar = 30.f;
static void drawHudHandles() {
  ImGuiIO& io = ImGui::GetIO();
  for (auto& he : kHudElements) {
    Module* m = client().mm().byId(he.id);
    if (!m || !m->enabled.load() || m->hudW <= 0.f) continue;
    const float w = std::max(m->hudW, 170.f), h = m->hudH;
    // the title stays on screen: under the element at the very top, pulled in at the right edge
    const float wx = std::clamp(m->hudDrawX, 0.f, std::max(0.f, io.DisplaySize.x - w));
    const bool below = m->hudDrawY < kHudBar;
    const float barY = below ? m->hudDrawY + h : m->hudDrawY - kHudBar;
    const ImVec2 elem{ m->hudDrawX, m->hudDrawY };
    char wname[48];
    snprintf(wname, sizeof(wname), "##hudbox%s", he.id);
    ImGui::SetNextWindowPos({ wx, std::min(barY, elem.y) }, ImGuiCond_Always);
    ImGui::SetNextWindowSize({ w, h + kHudBar }, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::Begin(wname, nullptr, kBareWindow | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PopStyleVar();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    auto dragArea = [&](const char* id, ImVec2 p, ImVec2 sz) {
      ImGui::SetCursorScreenPos(p);
      ImGui::InvisibleButton(id, { std::max(1.f, sz.x), std::max(1.f, sz.y) });
      bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
      if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.f)) {
        m->hudX = std::max(0.f, m->hudDrawX + io.MouseDelta.x);
        m->hudY = std::max(0.f, m->hudDrawY + io.MouseDelta.y);
        m->hudDrawX = m->hudX; m->hudDrawY = m->hudY;
      }
      if (ImGui::IsItemDeactivated()) client().scheduleSave();
      return hot;
    };
    bool dragHot = dragArea("##dragbar", { wx, barY }, { w - 56.f, kHudBar });
    dragHot |= dragArea("##dragelem", { wx, elem.y }, { w, h });
    dl->AddRect(elem, { elem.x + m->hudW, elem.y + h }, imc(dragHot ? kAccent : kOutline), 4.f, 0, dragHot ? 1.5f : 1.f);
    dl->AddRectFilled({ wx, barY }, { wx + w, barY + kHudBar }, imc(kSideHead), 5.f);
    sideIcon(dl, he.icon, { wx + 16.f, barY + kHudBar * 0.5f }, kText);
    ImGui::PushFont(g_fSmall);
    text(dl, g_fSmall, { wx + 32.f, midY(g_fSmall, barY, kHudBar) }, kText, he.label);
    ImGui::PopFont();
    ImGui::SetCursorScreenPos({ wx + w - 56.f, barY });
    if (ImGui::InvisibleButton("##pin", { 28.f, kHudBar })) { m->hudPinned = !m->hudPinned; client().scheduleSave(); }
    bool pinHot = ImGui::IsItemHovered();
    sideIcon(dl, IPin, { wx + w - 42.f, barY + kHudBar * 0.5f }, m->hudPinned ? 0xFFFFFFFF : kTextFaint);
    if (pinHot) tooltip(m->hudPinned ? "Shown while you play. Click to only show it here" : "Only shown here. Click to show it while you play");
    ImGui::SetCursorScreenPos({ wx + w - 28.f, barY });
    if (ImGui::InvisibleButton("##dots", { 28.f, kHudBar })) ImGui::OpenPopup("##modsettings");
    kebab(dl, { wx + w - 14.f, barY + kHudBar * 0.5f }, ImGui::IsItemHovered() ? 0xFFFFFFFF : kTextDim);
    modulePopup(*m);
    ImGui::End();
  }
}

// ---------------------------------------------------------------- where everything is
// One file, not part of the profiles: the panels stay put whichever profile is loaded.
static bool g_sideLoaded = false;
static std::string g_sideSaved;
static fs::path sideStatePath() { return dataDir() / "menu.json"; }

static std::string sideStateJson() {
  nlohmann::json j, panels = nlohmann::json::object();
  j["main"] = { g_mainPos.x, g_mainPos.y };
  if (g_qolPos.x >= 0.f) j["qol"] = { g_qolPos.x, g_qolPos.y };
  j["qolTab"] = g_qolTab;
  j["qolFolded"] = g_qolMin;
  for (int i = 0; i < PCount; i++) {
    const SideState& sp = g_side[i];
    if (!sp.placed) continue; // never opened: it finds a free spot the first time
    panels[kSideNames[i]] = { { "x", sp.pos.x }, { "y", sp.pos.y }, { "open", sp.open }, { "folded", sp.collapsed } };
  }
  j["panels"] = std::move(panels);
  return j.dump();
}

static void sideStateLoad() {
  g_sideLoaded = true;
  std::string data = readFile(sideStatePath());
  if (data.empty()) return;
  nlohmann::json j;
  try { j = nlohmann::json::parse(data); } catch (...) { return; } // a damaged file: the defaults
  auto point = [&](const char* key, ImVec2& out) {
    if (j.contains(key) && j[key].is_array() && j[key].size() == 2 && j[key][0].is_number() && j[key][1].is_number())
      out = { j[key][0].get<float>(), j[key][1].get<float>() };
  };
  point("main", g_mainPos);
  point("qol", g_qolPos);
  if (j.contains("qolTab") && j["qolTab"].is_number_integer()) g_qolTab = std::clamp(j["qolTab"].get<int>(), 0, 3);
  if (j.contains("qolFolded") && j["qolFolded"].is_boolean()) g_qolMin = j["qolFolded"].get<bool>();
  if (j.contains("panels") && j["panels"].is_object())
    for (int i = 0; i < PCount; i++) {
      if (!j["panels"].contains(kSideNames[i])) continue;
      const auto& e = j["panels"][kSideNames[i]];
      if (!e.is_object() || !e.contains("x") || !e["x"].is_number() || !e.contains("y") || !e["y"].is_number()) continue;
      SideState& sp = g_side[i];
      sp.pos = { e["x"].get<float>(), e["y"].get<float>() };
      sp.placed = true;
      sp.open = e.contains("open") && e["open"].is_boolean() && e["open"].get<bool>();
      sp.collapsed = e.contains("folded") && e["folded"].is_boolean() && e["folded"].get<bool>();
    }
  g_sideSaved = sideStateJson();
}

// Every move and every open or close ends with the mouse button coming up.
static void sideStateSave() {
  if (!ImGui::IsMouseReleased(ImGuiMouseButton_Left)) return;
  std::string now = sideStateJson();
  if (now == g_sideSaved) return;
  g_sideSaved = std::move(now);
  writeFile(sideStatePath(), g_sideSaved);
}

static void drawSidebar() {
  if (!g_sideLoaded) sideStateLoad();
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 0.f, 0.f });
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 0.f, 0.f });
  ImGui::PushStyleColor(ImGuiCol_WindowBg, cv(kSideBg));
  std::string q = lower(g_search);
  if (g_qol) {
    drawHudHandles();
    drawQolGrid(q);
    if (g_side[POptions].open) drawSidePanel(POptions);
  } else {
    drawSideMain();
    for (int i = 0; i < PCount; i++)
      if (g_side[i].open) drawSidePanel(i);
  }
  drawSearchPill();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
  sideStateSave();
}

// ---------------------------------------------------------------- main render
void render() {
  bool open = client().menuOpen.load();
  client().hudEditing.store(false);
  float dt = ImGui::GetIO().DeltaTime;
  g_anim += ((open ? 1.f : 0.f) - g_anim) * std::min(1.f, dt * 11.f);
  if (g_anim < 0.004f && !open) { g_anim = 0.f; return; }
  if (g_anim > 0.996f && open) g_anim = 1.f;

  if (Module* opts = client().mm().byId("options")) {
    float hue = opts->fval("options-gui-hue");
    kAccent = theme::hueColor(hue);
    kAccentBg = theme::hueColor(hue, 0.855f, 0x26);
  }
  client().hudEditing.store(open && g_qol);

  ImGui::PushStyleVar(ImGuiStyleVar_Alpha, g_anim);
  ImGui::PushFont(g_fMain);
  drawSidebar();
  ImGui::PopFont();
  ImGui::PopStyleVar();
}

} // namespace grinch::internal::menu
