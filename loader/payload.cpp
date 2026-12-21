// Reads the launcher resources and stages the external executable.
#include "loader/payload.h"
#include "core/util.h"

#include <windows.h>

namespace grinch::loader {

std::vector<uint8_t> loadPayload(uint16_t resId) {
  std::vector<uint8_t> out;
  HRSRC rs = FindResourceW(nullptr, MAKEINTRESOURCEW(resId), RT_RCDATA);
  if (!rs) return out;
  HGLOBAL g = LoadResource(nullptr, rs);
  if (!g) return out;
  const uint8_t* p = (const uint8_t*)LockResource(g);
  DWORD sz = SizeofResource(nullptr, rs);
  if (!p || !sz) return out;
  out.assign(p, p + sz);
  return out;
}

std::wstring dropToTemp(const std::vector<uint8_t>& bytes, const wchar_t* ext) {
  wchar_t dir[MAX_PATH];
  if (!GetTempPathW(MAX_PATH, dir)) wcscpy_s(dir, L".");
  Rng r((uint64_t)nowUs());
  static const wchar_t* hex = L"0123456789abcdef";
  for (int attempt = 0; attempt < 8; attempt++) {
    wchar_t name[64];
    for (int i = 0; i < 14; i++) name[i] = hex[r.irange(0, 15)];
    name[14] = 0;
    std::wstring p = std::wstring(dir) + name + ext;
    HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) continue;
    DWORD wr = 0;
    BOOL ok = WriteFile(f, bytes.data(), (DWORD)bytes.size(), &wr, nullptr);
    CloseHandle(f);
    if (ok && wr == bytes.size()) return p;
    DeleteFileW(p.c_str());
  }
  return {};
}

} // namespace grinch::loader
