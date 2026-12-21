#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace grinch::loader {

inline constexpr uint16_t RES_DLL = 1;
inline constexpr uint16_t RES_EXTERNAL = 2;

std::vector<uint8_t> loadPayload(uint16_t resId);
std::wstring dropToTemp(const std::vector<uint8_t>& bytes, const wchar_t* ext);

} // namespace grinch::loader
