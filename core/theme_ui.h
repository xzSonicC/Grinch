// ImGui look & feel shared by the in-game menu and the loader: dark glass,
// purple accent, rounded everything. Pure presentation -- no client state.
#pragma once
#include "imgui.h"

namespace grinch::theme {

struct Fonts {
  ImFont* main = nullptr;
  ImFont* bold = nullptr;
  ImFont* small = nullptr;
};

// Load a Windows system font when it is installed.
ImFont* loadSystemFont(const wchar_t* file, float size, const ImFontConfig* config = nullptr);

// Apply the shared style and Segoe UI fonts after CreateContext.
Fonts applyImGui();

} // namespace grinch::theme
