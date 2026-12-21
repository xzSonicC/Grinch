// GRINCH shared palette. All colors are 0xAARRGGBB everywhere in core;
// renderers convert to their native format (ImGui wants ABGR floats) via abgr().
#pragma once
#include <cstdint>

namespace grinch::theme {

// Accent gradient (#9510ac -> #c131da) from the GRINCH visuals.
constexpr uint32_t ACCENT_A = 0xFF9510AC;
constexpr uint32_t ACCENT_B = 0xFFC131DA;
constexpr uint32_t ACCENT   = ACCENT_B;

// Backgrounds (#111111 / #161616 / #232323).
constexpr uint32_t BG0 = 0xFF111111;
constexpr uint32_t BG1 = 0xFF161616;
constexpr uint32_t BG2 = 0xFF232323;

constexpr uint32_t TEXT     = 0xFFE8E6E3;
constexpr uint32_t TEXT_DIM = 0xFF9A96A0;

// Semantic.
constexpr uint32_t GREEN  = 0xFF55E07F;
constexpr uint32_t RED     = 0xFFFF5C5C;
constexpr uint32_t ORANGE  = 0xFFFFAA55;
constexpr uint32_t YELLOW  = 0xFFFFE066;
constexpr uint32_t WHITE   = 0xFFFFFFFF;
constexpr uint32_t BLACK   = 0xFF000000;

// 0xAARRGGBB -> 0xAABBGGRR (ImGui's native packing).
inline uint32_t abgr(uint32_t argb) {
  return (argb & 0xFF00FF00u) | ((argb & 0x00FF0000u) >> 16) | ((argb & 0x000000FFu) << 16);
}
inline float r(uint32_t argb) { return (argb & 0xFF) / 255.f; }
inline float g(uint32_t argb) { return ((argb >> 8) & 0xFF) / 255.f; }
inline float b(uint32_t argb) { return ((argb >> 16) & 0xFF) / 255.f; }
inline float a(uint32_t argb) { return ((argb >> 24) & 0xFF) / 255.f; }

// The GUI Theme color for a hue in degrees, 0xAARRGGBB. Saturation and value are the accent's own.
inline uint32_t hueColor(float hue, float val = 0.855f, uint32_t alpha = 0xFF) {
  const float sat = 0.776f;
  float h = hue / 60.f;
  while (h < 0.f) h += 6.f;
  while (h >= 6.f) h -= 6.f;
  int sector = (int)h;
  float f = h - sector, p = val * (1.f - sat), q = val * (1.f - sat * f), t = val * (1.f - sat * (1.f - f));
  float c[6][3] = { { val, t, p }, { q, val, p }, { p, val, t }, { p, q, val }, { t, p, val }, { val, p, q } };
  auto byte = [](float x) { return (uint32_t)(x * 255.f + 0.5f); };
  return (alpha << 24) | (byte(c[sector][0]) << 16) | (byte(c[sector][1]) << 8) | byte(c[sector][2]);
}
static constexpr float kDefaultHue = 292.f; // ACCENT

// 0..1 mix of the accent gradient (t=0 -> A, t=1 -> B).
constexpr uint32_t accentMix(float t) {
  float r_ = (0x95 + (0xC1 - 0x95) * t);
  float g_ = (0x10 + (0x31 - 0x10) * t);
  float b_ = (0xAC + (0xDA - 0xAC) * t);
  return 0xFF000000u | ((uint32_t)b_ << 16) | ((uint32_t)g_ << 8) | (uint32_t)r_;
}

} // namespace grinch::theme
