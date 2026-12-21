// Shared ImGui theme (see theme_ui.h).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "core/theme_ui.h"
#include "core/theme.h"
#include <filesystem>
#include <windows.h>

namespace grinch::theme {

static ImVec4 cv(uint32_t argb) {
  return ImVec4(theme::r(argb), theme::g(argb), theme::b(argb), theme::a(argb));
}

ImFont* loadSystemFont(const wchar_t* file, float size, const ImFontConfig* config) {
  wchar_t windowsDir[MAX_PATH];
  UINT length = GetWindowsDirectoryW(windowsDir, MAX_PATH);
  if (!length || length >= MAX_PATH) return nullptr;
  auto path = std::filesystem::path(windowsDir) / L"Fonts" / file;
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error)) return nullptr;
  return ImGui::GetIO().Fonts->AddFontFromFileTTF(path.u8string().c_str(), size, config);
}

Fonts applyImGui() {
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr; // no imgui.ini on disk (zero artifacts)
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.MouseDrawCursor = false;

  auto loadFont = [](const wchar_t* const (&files)[3], float size) -> ImFont* {
    for (auto file : files) {
      ImFont* f = loadSystemFont(file, size);
      if (f) return f;
    }
    return nullptr;
  };
  const wchar_t* mainPaths[] = { L"SegoeUIVariable.ttf", L"segoeuisl.ttf", L"segoeui.ttf" };
  const wchar_t* boldPaths[] = { L"SegoeUIVariableDisplay.ttf", L"segoeuib.ttf", L"segoeui.ttf" };
  Fonts f;
  f.main = loadFont(mainPaths, 17.f);
  f.bold = loadFont(boldPaths, 18.f);
  f.small = loadFont(mainPaths, 14.f);
  if (!f.main) f.main = ImGui::GetIO().Fonts->AddFontDefault();
  if (!f.bold) f.bold = f.main;
  if (!f.small) f.small = f.main;

  ImGuiStyle& st = ImGui::GetStyle();
  st.WindowRounding = 18.f; st.ChildRounding = 14.f; st.FrameRounding = 10.f;
  st.PopupRounding = 12.f; st.GrabRounding = 8.f; st.ScrollbarRounding = 10.f;
  st.WindowBorderSize = 0.f; st.ChildBorderSize = 0.f; st.FrameBorderSize = 0.f; st.PopupBorderSize = 0.f;
  st.WindowPadding = { 20.f, 18.f }; st.FramePadding = { 12.f, 8.f };
  st.ItemSpacing = { 10.f, 10.f }; st.ItemInnerSpacing = { 10.f, 6.f };
  st.ScrollbarSize = 12.f; st.GrabMinSize = 10.f;

  st.Colors[ImGuiCol_Text] = cv(theme::TEXT);
  st.Colors[ImGuiCol_TextDisabled] = cv(theme::TEXT_DIM);
  st.Colors[ImGuiCol_WindowBg] = cv(0xF21B1B1E);
  st.Colors[ImGuiCol_PopupBg] = cv(0xF21B1B1E);
  st.Colors[ImGuiCol_Border] = cv(0x50C131DA);
  st.Colors[ImGuiCol_FrameBg] = cv(0xFF232323);
  st.Colors[ImGuiCol_FrameBgHovered] = cv(0xFF2C2C33);
  st.Colors[ImGuiCol_FrameBgActive] = cv(0xFF32323B);
  st.Colors[ImGuiCol_TitleBg] = cv(0xFF1B1B1E);
  st.Colors[ImGuiCol_TitleBgActive] = cv(0xFF1B1B1E);
  st.Colors[ImGuiCol_Button] = cv(0xFF232323);
  st.Colors[ImGuiCol_ButtonHovered] = cv(0xFF2A2A33);
  st.Colors[ImGuiCol_ButtonActive] = cv(0xFF9510AC);
  st.Colors[ImGuiCol_Header] = cv(0x00FFFFFF);
  st.Colors[ImGuiCol_HeaderHovered] = cv(0x22C131DA);
  st.Colors[ImGuiCol_HeaderActive] = cv(0x3AC131DA);
  st.Colors[ImGuiCol_SliderGrab] = cv(theme::ACCENT);
  st.Colors[ImGuiCol_SliderGrabActive] = cv(theme::ACCENT_B);
  st.Colors[ImGuiCol_CheckMark] = cv(theme::ACCENT);
  st.Colors[ImGuiCol_ScrollbarBg] = cv(0x00111111);
  st.Colors[ImGuiCol_ScrollbarGrab] = cv(0x55555555);
  st.Colors[ImGuiCol_ScrollbarGrabHovered] = cv(0x88888888);
  st.Colors[ImGuiCol_ScrollbarGrabActive] = cv(theme::ACCENT);
  st.Colors[ImGuiCol_ResizeGrip] = cv(0x00000000);
  st.Colors[ImGuiCol_Tab] = cv(0xFF232323);
  st.Colors[ImGuiCol_TabHovered] = cv(0xFF2A2A33);
  st.Colors[ImGuiCol_TabActive] = cv(0xFF9510AC);
  return f;
}

} // namespace grinch::theme
