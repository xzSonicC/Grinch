// Manual-map injector: maps a DLL image into the game process without
// LoadLibrary/CreateRemoteThread. The mapped image is an anonymous allocation
// (not in the PEB module list), its PE magic is wiped after init, relocations
// and imports are resolved against the TARGET process's module set, and the
// entry point runs via thread hijack (suspend -> redirect RIP -> restore).
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <string>

namespace grinch::loader {

struct InjectResult {
  bool ok = false;
  std::string error;
  uint8_t* remoteBase = nullptr; // where the image landed in the target
};

// `dll` = a full PE32+ DLL image (already decrypted). Synchronous.
InjectResult injectDll(DWORD pid, const uint8_t* dll, size_t size);

} // namespace grinch::loader
