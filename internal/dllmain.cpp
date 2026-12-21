// GRINCH internal DLL entry. The loader manual-maps us; we boot a thread that waits
// for the game's GL context (opengl32.dll loaded) and installs the swap hook.
// Everything else is lazy inside the hook. No files, no registry, no cleanup needed.
#include "internal/internal.h"
#include "core/util.h"
#include "core/threads.h"

// Pre-CRT probe the mapper invokes before the entry point. Raw kernel32 only
// (no CRT calls): if this logs, mapped code + IAT + relocs all work and a
// later crash is inside the CRT startup path itself.
extern "C" __declspec(dllexport) void __cdecl grinchProbe() {
  if (!GetEnvironmentVariableA("GRINCH_DEBUG", nullptr, 0)) return;
  char path[MAX_PATH] = {0};
  DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", path, MAX_PATH - 32);
  if (!n || n >= MAX_PATH - 32) return;
  for (const char* p = "\\GRINCH\\probe.log"; *p; p++) path[n++] = *p;
  HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  DWORD w = 0;
  const char msg[] = "probe: mapped code alive\r\n";
  WriteFile(f, msg, (DWORD)sizeof(msg) - 1, &w, nullptr);
  CloseHandle(f);
}

// ---- crash guard -----------------------------------------------------------
// A manually mapped image that faults inside its CRT startup leaves no trail:
// the stub runs the entry on a private stack WER does not know about, so the
// dump it writes misses both the image and the active stack. The guard is a
// CRT-free vectored exception handler the mapper installs before the entry; it
// copies each exception record and the raw stack above RSP into guard.log and
// lets the exception continue (WER still gets it). Raw kernel32 only.
namespace {
volatile LONG g_inGuard = 0;

__declspec(noinline) void gWrite(HANDLE f, const void* p, DWORD n) {
  DWORD w = 0;
  WriteFile(f, p, n, &w, nullptr);
}
__declspec(noinline) void gStr(HANDLE f, const char* s) {
  DWORD n = 0;
  while (s[n]) n++;
  gWrite(f, s, n);
}
__declspec(noinline) void gHex(HANDLE f, uint64_t v, DWORD digits) {
  char buf[16];
  for (DWORD i = digits; i-- > 0;) {
    unsigned d = (unsigned)(v & 0xF);
    v >>= 4;
    buf[i] = (char)(d < 10 ? '0' + d : 'A' + d - 10);
  }
  gWrite(f, buf, digits);
}

// SEH-protected: the stack may run into an unmapped page at its top edge, and
// a fault inside the handler must not turn into nested dispatch.
__declspec(noinline) void gStack(HANDLE f, uint64_t rsp) {
  __try {
    gStr(f, " stack:");
    uint64_t* sp = (uint64_t*)rsp;
    for (int i = 0; i < 48; i++) {
      gStr(f, " ");
      gHex(f, sp[i], 16);
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    gStr(f, " <stack unreadable>");
  }
}

__declspec(noinline) LONG WINAPI grinchVEH(PEXCEPTION_POINTERS ep) {
  // skip guard pages (JVM stack banging) and stay out of our own logging
  if (g_inGuard || ep->ExceptionRecord->ExceptionCode == 0x80000001 ||
      !GetEnvironmentVariableA("GRINCH_DEBUG", nullptr, 0))
    return EXCEPTION_CONTINUE_SEARCH;
  char path[MAX_PATH] = {0};
  DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", path, MAX_PATH - 32);
  if (!n || n >= MAX_PATH - 32) return EXCEPTION_CONTINUE_SEARCH;
  InterlockedExchange(&g_inGuard, 1);
  for (const char* p = "\\GRINCH\\guard.log"; *p; p++) path[n++] = *p;
  HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f != INVALID_HANDLE_VALUE) {
    SetFilePointer(f, 0, nullptr, FILE_END);
    EXCEPTION_RECORD* er = ep->ExceptionRecord;
    CONTEXT* c = ep->ContextRecord;
    gStr(f, "[guard] tick="); gHex(f, GetTickCount(), 8);
    gStr(f, " code="); gHex(f, (uint64_t)(uint32_t)er->ExceptionCode, 8);
    gStr(f, " addr="); gHex(f, (uint64_t)er->ExceptionAddress, 16);
    if (er->NumberParameters >= 2) {
      gStr(f, " p0="); gHex(f, er->ExceptionInformation[0], 16);
      gStr(f, " p1="); gHex(f, er->ExceptionInformation[1], 16);
    }
    gStr(f, " rip="); gHex(f, c->Rip, 16);
    gStr(f, " rsp="); gHex(f, c->Rsp, 16);
    gStr(f, " rcx="); gHex(f, c->Rcx, 16);
    gStr(f, " rdx="); gHex(f, c->Rdx, 16);
    gStr(f, " r8="); gHex(f, c->R8, 16);
    gStack(f, c->Rsp);
    gStr(f, "\r\n");
    CloseHandle(f);
  }
  InterlockedExchange(&g_inGuard, 0);
  return EXCEPTION_CONTINUE_SEARCH;
}
} // namespace

// The mapper queues this right before the entry point (after grinchProbe).
extern "C" __declspec(dllexport) void __cdecl grinchGuard() {
  if (!GetEnvironmentVariableA("GRINCH_DEBUG", nullptr, 0)) {
    AddVectoredExceptionHandler(1, grinchVEH); // still useful: VEH logs nothing without the env var
    return;
  }
  char path[MAX_PATH] = {0};
  DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", path, MAX_PATH - 32);
  if (n && n < MAX_PATH - 32) {
    for (const char* p = "\\GRINCH\\guard.log"; *p; p++) path[n++] = *p;
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
      const char msg[] = "guard: installed\r\n";
      DWORD w = 0;
      WriteFile(f, msg, (DWORD)sizeof(msg) - 1, &w, nullptr);
      CloseHandle(f);
    }
  }
  AddVectoredExceptionHandler(1, grinchVEH);
}

// First static initializer to run (init_seg lib): brackets the CRT ctor pass.
// If guard.log shows an exception but this line is missing from debug.log, the
// fault is in the CRT prologue or an earlier lib-seg ctor, not module code.
#pragma init_seg(lib)
struct GrinchCrtMark {
  GrinchCrtMark() {
    if (!GetEnvironmentVariableA("GRINCH_DEBUG", nullptr, 0)) return;
    char path[MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", path, MAX_PATH - 32);
    if (!n || n >= MAX_PATH - 32) return;
    for (const char* p = "\\GRINCH\\guard.log"; *p; p++) path[n++] = *p;
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                          OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    SetFilePointer(f, 0, nullptr, FILE_END);
    const char msg[] = "crt: static init begins\r\n";
    DWORD w = 0;
    WriteFile(f, msg, (DWORD)sizeof(msg) - 1, &w, nullptr);
    CloseHandle(f);
  }
};
static GrinchCrtMark g_grinchCrtMark;

// ---- entry wrapper ---------------------------------------------------------
// The mapper calls this instead of the raw CRT entry. Exceptions raised while
// running on the stub's private stack cannot take the normal benign path: the
// frame chain dead-ends in the anonymous stub region, so even an informational
// raise (OutputDebugStringA's DBG_RIPEXCEPTION etc.) turns fatal and WER
// kills the game. This wrapper swallows informational codes (severity below
// error -- they are debugger notifications, not faults) by resuming past the
// raise, and lets real faults propagate to WER unchanged.
__declspec(noinline) LONG WINAPI grinchEntryFilter(PEXCEPTION_POINTERS ep) {
  DWORD code = ep->ExceptionRecord->ExceptionCode;
  if (GetEnvironmentVariableA("GRINCH_DEBUG", nullptr, 0)) {
    char path[MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", path, MAX_PATH - 32);
    if (n && n < MAX_PATH - 32) {
      for (const char* p = "\\GRINCH\\guard.log"; *p; p++) path[n++] = *p;
      HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (f != INVALID_HANDLE_VALUE) {
        SetFilePointer(f, 0, nullptr, FILE_END);
        gStr(f, "[entry] code=");
        gHex(f, (uint64_t)code, 8);
        gStr(f, " rip=");
        gHex(f, ep->ContextRecord->Rip, 16);
        gStr(f, " -> ");
        gStr(f, (code & 0x80000000) ? "propagate\r\n" : "resume\r\n");
        CloseHandle(f);
      }
    }
  }
  return (code & 0x80000000) ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_CONTINUE_EXECUTION;
}

extern "C" __declspec(dllexport) BOOL __cdecl grinchEntryWrap(uint64_t entryVa,
                                                           uint64_t hinst,
                                                           uint64_t reason) {
  // The entry thread is a hijacked game thread. The mapper gave the image a TLS
  // index but nobody allocated this thread's block, and a recycled index can
  // even hold a stale foreign pointer. Force a template-copied block before
  // any CRT code touches gs:[0x58][index]: the magic-static epoch in the
  // template (0x80000000) is what keeps unconstructed statics on the init
  // path -- a zeroed or stale epoch makes every getter fast-path past its ctor
  // and the first container use crashes on NULL buckets.
  grinch::tlsEnsureCurrentThread(true, DLL_PROCESS_ATTACH);
  __try {
    auto entry = (BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID))entryVa;
    return entry((HINSTANCE)hinst, (DWORD)reason, nullptr);
  } __except (grinchEntryFilter(GetExceptionInformation())) {
    return TRUE; // unreachable: info codes resume, faults propagate
  }
}

static DWORD WINAPI boot(LPVOID) {
  grinch::dlogf("internal: boot start");
  for (int i = 0; i < 1200 && !GetModuleHandleA("opengl32.dll"); i++) Sleep(250);
  if (!GetModuleHandleA("opengl32.dll")) {
    grinch::dlogf("internal: opengl32 never appeared");
    return 0;
  }
  if (!grinch::internal::installSwapHook()) grinch::dlogf("internal: swap hook install failed");
  return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    grinch::dlogf("internal: dllmain attach");
    DisableThreadLibraryCalls(h);
    // grinch::Thread: raw CreateThread alone leaves the thread without the image's
    // TLS block (the mapper only bootstrapped threads it ran code on), so any
    // CRT per-thread access in the boot path would fault.
    static grinch::Thread t = grinch::Thread([] { boot(nullptr); });
    grinch::dlogf("internal: dllmain attach done");
  }
  return TRUE;
}
