// GRINCH thread helper for images the OS loader does not know about.
//
// In the internal build the DLL is manually mapped: nothing registers it with
// ntdll's TLS module list, so the OS never allocates its TLS block nor runs its
// TLS callbacks on any thread. Every thread that runs payload code needs a block
// copied from the image's TLS template. The block is not optional:
//  - a NULL block faults the first magic-static guard read (gs:[0x58][index]+4)
//  - a ZEROED or STALE block is worse: the template's slot 4 is the per-thread
//    magic-static epoch, initialized to 0x80000000 (INT_MIN). The compiled
//    guard checks `guard <= epoch -> fast path`; with a zeroed/stale epoch >= 0
//    an UNCONSTRUCTED static (fresh guard 0) compares as already-initialized,
//    so the getter hands back zero-filled storage and the first use crashes.
// A faithful template copy is the only safe initial state.
//
// Stale blocks come from TLS index recycling: TlsAlloc in the target can hand
// back a slot a game library used and freed, and freed slots keep their old
// per-thread values. The entry wrapper therefore forces an overwrite (the old
// foreign pointer is not safely freeable, so it just leaks ~16 bytes once).
#pragma once
#include "core/util.h"
#include <functional>

namespace grinch {

extern "C" IMAGE_TLS_DIRECTORY _tls_used; // linker-provided (.rdata)

namespace tlsdiag {
// CRT-free bootstrap diagnostics: kernel32 only. Appends one line per event to
// a fixed log so a failed TLS bootstrap can be told apart from a cleared slot.
// Gated on GRINCH_DEBUG so a production inject writes nothing.
inline void hex(char* p, int& n, uint64_t v) {
  static const char d[] = "0123456789ABCDEF";
  p[n++] = '0'; p[n++] = 'x';
  bool started = false;
  for (int i = 60; i >= 0; i -= 4) {
    char c = d[(v >> i) & 0xF];
    if (c != '0' || started || i == 0) { p[n++] = c; started = true; }
  }
}
inline void log(const char* tag, uint64_t a, uint64_t b, uint64_t c) {
  if (!GetEnvironmentVariableA("GRINCH_DEBUG", nullptr, 0)) return;
  HANDLE f = CreateFileW(L"C:\\Users\\rey\\Downloads\\Client\\GRINCH-Client\\build\\test\\tlsboot.log",
                        FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  char buf[224]; int n = 0;
  buf[n++] = '['; hex(buf, n, GetCurrentThreadId()); buf[n++] = ']'; buf[n++] = ' ';
  while (*tag && n < 190) buf[n++] = *tag++;
  buf[n++] = ' '; hex(buf, n, a);
  buf[n++] = ' '; hex(buf, n, b);
  buf[n++] = ' '; hex(buf, n, c);
  buf[n++] = '\r'; buf[n++] = '\n';
  DWORD wr = 0; WriteFile(f, buf, (DWORD)n, &wr, nullptr);
  CloseHandle(f);
}
} // namespace tlsdiag

// Give the CURRENT thread a template-copied TLS block for the image's
// __tls_index (the mapper allocates the index in the target; blocks are ours to
// make). CRT-free: VirtualAlloc/Tls*/raw loops only, safe before _CRT_INIT and
// callable per-frame. force=true replaces a stale recycled-slot value;
// force=false is the cheap idempotent path for fresh or already-set threads.
inline void tlsEnsureCurrentThread(bool force, DWORD reason) {
  IMAGE_TLS_DIRECTORY* t = &_tls_used;
  if (!t->AddressOfIndex) { tlsdiag::log("no-idx", (uintptr_t)t, 0, 0); return; }
  DWORD idx = *(DWORD*)t->AddressOfIndex;
  if (idx == TLS_OUT_OF_INDEXES) { tlsdiag::log("bad-idx", idx, 0, 0); return; }
  void* before = TlsGetValue(idx);
  if (before && !force) return; // already set: cheapest path, no log, no alloc
  size_t init = t->EndAddressOfRawData >= t->StartAddressOfRawData
                    ? (size_t)(t->EndAddressOfRawData - t->StartAddressOfRawData) : 0;
  size_t size = init + t->SizeOfZeroFill;
  BYTE* block = (BYTE*)VirtualAlloc(nullptr, size < 16 ? 16 : size,
                                    MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  tlsdiag::log(force ? "force" : "enter", idx, (uintptr_t)before, (uintptr_t)block);
  if (!block) return;
  const BYTE* src = (const BYTE*)t->StartAddressOfRawData;
  for (size_t i = 0; i < init; i++) block[i] = src[i]; // no CRT yet
  BOOL sr = TlsSetValue(idx, block);
  tlsdiag::log("set", sr, (uintptr_t)TlsGetValue(idx), init);
  if (!sr) return;
  PIMAGE_TLS_CALLBACK* cb = (PIMAGE_TLS_CALLBACK*)t->AddressOfCallBacks;
  for (; cb && *cb; cb++) (*cb)(nullptr, reason, nullptr);
}

class Thread {
public:
  Thread() = default;
  ~Thread() { if (handle_) join(); } // an un-joined thread would outlive its state
  Thread(const Thread&) = delete;
  Thread& operator=(const Thread&) = delete;
  Thread(Thread&& o) noexcept : handle_(o.handle_) { o.handle_ = nullptr; }
  Thread& operator=(Thread&& o) noexcept {
    if (this != &o) {
      if (handle_) join();
      handle_ = o.handle_;
      o.handle_ = nullptr;
    }
    return *this;
  }

  template <class F>
  explicit Thread(F&& fn) {
    struct Ctx {
      std::function<void()> fn;
    };
    Ctx* ctx = new Ctx();
    ctx->fn = std::forward<F>(fn);
    handle_ = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
      auto* c = (Ctx*)p;
      // ---- CRT-free TLS bootstrap ------------------------------------------
      // A brand-new thread starts with every TLS slot NULL, so the cheap path
      // allocates the block; the payload below then runs with the CRT usable.
      tlsEnsureCurrentThread(false, DLL_THREAD_ATTACH);
      // ---- payload (CRT fully usable from here) ---------------------------
      c->fn();
      // ---- no detach here ---------------------------------------------------
      // After this lambda returns, the OS runs FLS destructors and the CRT's
      // own thread-exit path, which walks our TLS callbacks with
      // DLL_THREAD_DETACH itself and reads the block. Clearing the slot or
      // freeing the block here killed the process on every serve-thread exit:
      // the CRT's FLS destructor read gs:[0x58][index] == NULL and faulted.
      // The loader keeps TLS blocks alive until LdrShutdownThread; nobody runs
      // that for a manual image, so the block (a few dozen bytes) stays for
      // the thread's life. Running the DETACH callbacks here would also
      // double-run them — the CRT's FLS destructor walks the array itself.
      delete c;
      return 0;
    }, ctx, 0, nullptr);
    if (!handle_) delete ctx;
  }

  bool joinable() const { return handle_ != nullptr; }
  void join() {
    if (handle_) {
      WaitForSingleObject(handle_, INFINITE);
      CloseHandle(handle_);
      handle_ = nullptr;
    }
  }
  void detach() {
    if (handle_) {
      CloseHandle(handle_);
      handle_ = nullptr;
    }
  }

private:
  HANDLE handle_ = nullptr;
};

} // namespace grinch
