// See inject.h. x64 only (the game is a 64-bit javaw).
#include "loader/inject.h"
#include "loader/payload.h"
#include "core/util.h"

#include <tlhelp32.h>
#include <cctype>
#include <cstring>
#include <cwctype>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace grinch::loader {

// ---------------------------------------------------------------- remote memory
static bool rpm(HANDLE proc, uint64_t addr, void* out, size_t n) {
  SIZE_T rd = 0;
  return ReadProcessMemory(proc, (LPCVOID)addr, out, n, &rd) && rd == n;
}
static bool wpm(HANDLE proc, uint64_t addr, const void* in, size_t n) {
  SIZE_T wr = 0;
  return WriteProcessMemory(proc, (LPVOID)addr, in, n, &wr) && wr == n;
}

static std::wstring lowerName(const wchar_t* path) {
  std::wstring s = path;
  size_t slash = s.find_last_of(L"\\/");
  if (slash != std::wstring::npos) s = s.substr(slash + 1);
  for (auto& c : s) c = (wchar_t)towlower(c);
  return s;
}

// ---------------------------------------------------------------- target modules
struct RemoteModules {
  std::map<std::wstring, uint8_t*> bases; // "kernel32.dll" -> base in target

  static RemoteModules snapshot(DWORD pid) {
    RemoteModules out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) {
      dlogf("mapper: snapshot failed (gle=%lu)", GetLastError());
      return out;
    }
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
      do {
        if (grinchDebugOn()) dlogf("mapper:   %-20ls @ %p", lowerName(me.szExePath).c_str(), me.modBaseAddr);
        out.bases[lowerName(me.szExePath)] = me.modBaseAddr;
      } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);
    return out;
  }

  uint8_t* find(const char* dllA) const {
    std::wstring s;
    for (const char* p = dllA; *p; p++) s += (wchar_t)tolower((unsigned char)*p);
    auto it = bases.find(s);
    return it == bases.end() ? nullptr : it->second;
  }
};

// Parse a module's export table IN THE TARGET and cache name -> address.
// Forwarded exports (kernel32!EnterCriticalSection -> ntdll!RtlEnterCritical-
// Section, cached by the loader as a pointer to the "DLL.Func" string in
// .rdata) are resolved through the chain -- otherwise the IAT gets the string
// address and the first call executes .rdata (DEP fault, kills the game).
class RemoteExports {
public:
  void setProcess(HANDLE proc) { proc_ = proc; }
  void setBases(const RemoteModules* m) { mods_ = m; }

  uint8_t* fn(const char* dllA, const char* func) {
    missDll_.clear();
    missFunc_.clear();
    return resolve(dllA, func, 0);
  }
  // after fn() returned null: the (dll, func) pair the LoadLibrary phase should
  // load and retry -- the queried name, or the forwarder target it walked to
  const std::string& missDll() const { return missDll_; }
  const std::string& missFunc() const { return missFunc_; }

  uint8_t* resolve(const char* dllA, const char* func, int depth) {
    if (depth > 4) {
      dlogf("exports: forwarder chain too deep at %s!%s", dllA, func);
      return nullptr;
    }
    // forwarder targets use "#ord"; the cache keys by-ordinal entries "@ord"
    std::string key = func[0] == '#' ? "@" + std::string(func + 1) : func;
    std::wstring dll = lower(dllA);
    uint8_t* base = mods_->find(dllA);
    if (!base) {
      // apiset names ("api-ms-*") resolve virtually in the target and never
      // appear in remote snapshots: resolve in OUR process, translate through
      // the host module's base in the target (same file -> same RVAs)
      auto& cache = cache_[dll];
      auto cit = cache.find(key);
      if (cit != cache.end() && cit->second.addr) return cit->second.addr;
      uint8_t* r = localFallback(dllA, func);
      if (r) {
        dlogf("exports: %s!%s -> apiset host @ %p", dllA, func, r);
        cache[key].addr = r;
        return r;
      }
      // still nothing: the LoadLibrary phase may load it and retry
      dlogf("exports: %s not in target snapshot", dllA);
      missDll_ = dllA;
      missFunc_ = func;
      return nullptr;
    }
    auto& cache = cache_[dll];
    // a failed parse stays unmarked so a later snapshot (post-LoadLibrary) retries
    if (!loaded_.count(dll) && loadExports(base, cache, dllA)) loaded_.insert(dll);
    auto it = cache.find(key);
    if (it == cache.end()) {
      dlogf("exports: miss %s!%s (cache %zu names, parsed=%d)", dllA, func, cache.size(),
            loaded_.count(dll) ? 1 : 0);
      return nullptr;
    }
    if (it->second.addr) return it->second.addr;
    // forwarder: "DLL.Func" (or "DLL.#ord"); the dll needs its .dll suffix to
    // match the module map keys
    std::string tdn = it->second.fwdDll;
    for (auto& c : tdn) c = (char)tolower((unsigned char)c);
    if (tdn.find('.') == std::string::npos) tdn += ".dll";
    uint8_t* r = resolve(tdn.c_str(), it->second.fwdFunc.c_str(), depth + 1);
    if (r) dlogf("exports: %s!%s -> %s!%s @ %p", dllA, func, tdn.c_str(),
                it->second.fwdFunc.c_str(), r);
    else if (!missDll_.empty()) {
      dlogf("exports: %s!%s forwarded to unloaded %s!%s", dllA, func,
            missDll_.c_str(), missFunc_.c_str());
    }
    return r;
  }

private:
  HANDLE proc_ = nullptr;
  const RemoteModules* mods_ = nullptr;
  struct Ent {
    uint8_t* addr = nullptr;
    std::string fwdDll, fwdFunc; // set when the export is a forwarder
  };
  std::map<std::wstring, std::map<std::string, Ent>> cache_;
  std::set<std::wstring> loaded_;
  std::string missDll_, missFunc_;

  static std::wstring lower(const std::string& s) {
    std::wstring w;
    for (char c : s) w += (wchar_t)tolower((unsigned char)c);
    return w;
  }

  // Resolve a name this loader process can load (apisets, or a DLL the game
  // hasn't mapped yet) and translate the result to the target: find which
  // local module owns the function, then apply its RVA to that module's base
  // in the game. Only safe because both processes run the same system files.
  uint8_t* localFallback(const char* dllA, const char* func) {
    HMODULE h = GetModuleHandleA(dllA);
    if (!h) h = LoadLibraryA(dllA);
    if (!h) return nullptr;
    FARPROC p = func[0] == '#'
        ? GetProcAddress(h, (LPCSTR)(uintptr_t)(WORD)atoi(func + 1))
        : GetProcAddress(h, func);
    if (!p) return nullptr;
    std::string owner;
    uint8_t* localBase = nullptr;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap != INVALID_HANDLE_VALUE) {
      MODULEENTRY32W me{};
      me.dwSize = sizeof(me);
      if (Module32FirstW(snap, &me)) {
        do {
          uint64_t b = (uint64_t)me.modBaseAddr;
          if ((uint64_t)p >= b && (uint64_t)p < b + me.modBaseSize) {
            localBase = me.modBaseAddr;
            std::wstring w = lowerName(me.szExePath);
            owner.assign(w.begin(), w.end());
            break;
          }
        } while (Module32NextW(snap, &me));
      }
      CloseHandle(snap);
    }
    if (!localBase) return nullptr;
    uint8_t* tb = mods_->find(owner.c_str());
    if (!tb) {
      dlogf("exports: %s!%s lives in %s, not mapped in the target", dllA, func, owner.c_str());
      return nullptr;
    }
    return tb + ((uint8_t*)p - localBase);
  }

  // An RVA inside the export directory means the export is a forwarder: the
  // bytes at base+rva are the ASCII "TargetDll.TargetFunc" (or "#ord") string,
  // not code. Store the chain link; resolve() follows it.
  void store(uint8_t* base, uint32_t rva, const IMAGE_DATA_DIRECTORY& ed, Ent& e) {
    if (rva >= ed.VirtualAddress && rva < ed.VirtualAddress + ed.Size) {
      char buf[64];
      if (rpm(proc_, (uint64_t)base + rva, buf, sizeof(buf))) {
        buf[sizeof(buf) - 1] = 0;
        const char* dot = strchr(buf, '.');
        if (dot) {
          e.fwdDll.assign(buf, dot - buf);
          e.fwdFunc.assign(dot + 1);
          return;
        }
      }
    }
    e.addr = base + rva;
  }

  bool loadExports(uint8_t* base, std::map<std::string, Ent>& out, const char* tag) {
    uint8_t hdr[0x400];
    if (!rpm(proc_, (uint64_t)base, hdr, sizeof(hdr))) {
      dlogf("exports: %s hdr read failed (gle=%lu)", tag, GetLastError());
      return false;
    }
    if (hdr[0] != 'M' || hdr[1] != 'Z') {
      dlogf("exports: %s bad MZ", tag);
      return false;
    }
    uint32_t lfanew;
    memcpy(&lfanew, hdr + 0x3C, 4);
    if (lfanew + 4 + sizeof(IMAGE_FILE_HEADER) + sizeof(IMAGE_OPTIONAL_HEADER64) > sizeof(hdr)) {
      dlogf("exports: %s lfanew %u out of bounds", tag, lfanew);
      return false;
    }
    if (memcmp(hdr + lfanew, "PE\0\0", 4) != 0) {
      dlogf("exports: %s bad PE sig", tag);
      return false;
    }
    auto fh = (const IMAGE_FILE_HEADER*)(hdr + lfanew + 4);
    auto oh = (const IMAGE_OPTIONAL_HEADER64*)((const uint8_t*)fh + sizeof(IMAGE_FILE_HEADER));

    const IMAGE_DATA_DIRECTORY& ed = oh->DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!ed.VirtualAddress || !ed.Size) return true; // no exports at all

    IMAGE_EXPORT_DIRECTORY exd{};
    if (!rpm(proc_, (uint64_t)base + ed.VirtualAddress, &exd, sizeof(exd))) {
      dlogf("exports: %s export dir read failed (gle=%lu)", tag, GetLastError());
      return false;
    }
    if (!exd.AddressOfFunctions) return true;

    std::vector<uint32_t> funcs(exd.NumberOfFunctions);
    if (!funcs.empty() &&
        !rpm(proc_, (uint64_t)base + exd.AddressOfFunctions, funcs.data(), funcs.size() * 4)) {
      dlogf("exports: %s funcs read failed n=%u (gle=%lu)", tag, exd.NumberOfFunctions, GetLastError());
      return false;
    }
    for (uint32_t i = 0; i < funcs.size(); i++)
      store(base, funcs[i], ed, out["@" + std::to_string(i + exd.Base)]); // by real ordinal

    if (!exd.NumberOfNames || !exd.AddressOfNames) return true;
    std::vector<uint32_t> names(exd.NumberOfNames);
    std::vector<uint16_t> ords(exd.NumberOfNames); // name ordinals are 16-bit
    if (!rpm(proc_, (uint64_t)base + exd.AddressOfNames, names.data(), names.size() * 4)) {
      dlogf("exports: %s names read failed n=%u (gle=%lu)", tag, exd.NumberOfNames, GetLastError());
      return false;
    }
    if (!rpm(proc_, (uint64_t)base + exd.AddressOfNameOrdinals, ords.data(), ords.size() * 2)) {
      dlogf("exports: %s ords read failed n=%u (gle=%lu)", tag, exd.NumberOfNames, GetLastError());
      return false;
    }

    char name[64];
    uint32_t readOk = 0, cached = 0, fwd = 0;
    for (uint32_t i = 0; i < exd.NumberOfNames; i++) {
      if (!rpm(proc_, (uint64_t)base + names[i], name, sizeof(name))) continue;
      readOk++;
      name[sizeof(name) - 1] = 0;
      if (ords[i] < funcs.size()) {
        Ent& e = out[name];
        store(base, funcs[ords[i]], ed, e);
        if (e.addr) cached++;
        else fwd++;
      }
    }
    if (exd.NumberOfNames) {
      char first[24] = "(none)";
      if (readOk) { memcpy(first, name, 23); first[23] = 0; }
      dlogf("exports: %s parsed n=%u funcs=%u base=%u readOk=%u cached=%u fwd=%u first='%s'",
            tag, exd.NumberOfNames, exd.NumberOfFunctions, exd.Base, readOk, cached, fwd, first);
    }
    return true;
  }
};

// A module's mapped range in the target (ntdll feeds the wait-return fixup).
static bool moduleRange(HANDLE proc, const RemoteModules& mods, uint64_t& base, uint64_t& size) {
  uint8_t* b = mods.find("ntdll.dll");
  if (!b) return false;
  IMAGE_DOS_HEADER dos{};
  if (!rpm(proc, (uint64_t)b, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) return false;
  IMAGE_NT_HEADERS64 nth{};
  if (!rpm(proc, (uint64_t)b + dos.e_lfanew, &nth, sizeof(nth)) ||
      nth.Signature != IMAGE_NT_SIGNATURE)
    return false;
  base = (uint64_t)b;
  size = nth.OptionalHeader.SizeOfImage;
  return true;
}

// ---------------------------------------------------------------- thread hijack
// Run calls on a hijacked thread of the target. Each call gets (rcx, rdx, r8);
// rax lands in a result slot. The stub parks in a tight loop; we restore the
// original context (incl. RIP/RSP) once the completion flag is set.
//
// Scheduling: a thread parked in a long kernel wait may not run the stub for
// seconds (or ever), so each thread only gets a short window before it is put
// back and the next one is tried. The cheap rounds (TlsAlloc, LoadLibrary)
// double as probes -- the thread that answers is remembered and gets the long
// window for the entry, so slow work lands on a thread proven to execute.
//
// Restore: a thread that woke from its wait into the stub has consumed that
// wait. Its saved context still holds the pre-syscall registers (RAX = the
// syscall number), but the satisfied wait would have returned STATUS_SUCCESS --
// so for contexts parked inside ntdll, RAX is restored to 0 the way the
// woken wait left it. Without this the wait's return path walks stale state
// (observed: read AV in kernel32!EnterCriticalSection killing the game).
struct StubCall { uint64_t fn, a0, a1, a2; };

struct HijackOpts {
  uint64_t perThreadMs = 400;  // window for an ordinary thread
  uint64_t preferredMs = 0;    // window for the probed thread (0 = perThreadMs)
  uint64_t totalMs = 5000;     // budget for the whole round
  DWORD preferredTid = 0;      // probed thread to try first
  uint64_t ntdllBase = 0, ntdllSize = 0; // wait-return fixup range
  DWORD* ranOnTid = nullptr;   // out: the thread that executed the calls
};

static bool runOnThread(HANDLE proc, DWORD pid, const std::vector<StubCall>& calls,
                       std::vector<uint64_t>& results, const HijackOpts& o) {
  const size_t n = calls.size();
  results.assign(n, 0);
  if (!n) return true;

  // Layout: [results+flag][code][private stack]. The stub switches to its own
  // stack, so the hijacked thread's real stack is never written -- restoring
  // its context is always safe even if it was parked inside a kernel wait with
  // live wait blocks below RSP.
  const size_t resultsBytes = n * 8 + 8; // result slots + flag
  const size_t codeCap = 64 + n * 64;
  const size_t kStack = 0x10000; // 64 KB is plenty for the CRT entry path
  const size_t total = (resultsBytes + codeCap + kStack + 0xFFF) & ~size_t(0xFFF);
  uint8_t* scratch = (uint8_t*)VirtualAllocEx(proc, nullptr, total,
                                             MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
  if (!scratch) return false;
  const uint64_t resultsAddr = (uint64_t)scratch;
  const uint64_t flagAddr = (uint64_t)scratch + n * 8;
  const uint64_t codeAddr = (uint64_t)scratch + resultsBytes;
  const uint64_t stackTop = (uint64_t)scratch + total; // page-aligned, grows down

  std::vector<uint8_t> code;
  code.reserve(codeCap);
  auto emit = [&](const void* p, size_t sz) { code.insert(code.end(), (const uint8_t*)p, (const uint8_t*)p + sz); };
  auto imm64 = [&](uint64_t v) { emit(&v, 8); };

  // movabs rsp, stackTop ; sub rsp, 0x20 -- own stack, 16-byte aligned at the
  // call (so the callee sees rsp%16==8) with proper shadow space.
  const uint8_t movRsp[] = { 0x48, 0xBC }; emit(movRsp, 2); imm64(stackTop);
  const uint8_t subRsp[] = { 0x48, 0x83, 0xEC, 0x20 }; emit(subRsp, 4);
  for (size_t i = 0; i < n; i++) {
    const uint8_t movRcx[] = { 0x48, 0xB9 }; emit(movRcx, 2); imm64(calls[i].a0);
    const uint8_t movRdx[] = { 0x48, 0xBA }; emit(movRdx, 2); imm64(calls[i].a1);
    const uint8_t movR8[] = { 0x49, 0xB8 }; emit(movR8, 2); imm64(calls[i].a2);
    const uint8_t movRax[] = { 0x48, 0xB8 }; emit(movRax, 2); imm64(calls[i].fn);
    const uint8_t callRax[] = { 0x48, 0xFF, 0xD0 }; emit(callRax, 3);
    const uint8_t movRcx2[] = { 0x48, 0xB9 }; emit(movRcx2, 2); imm64(resultsAddr + i * 8);
    const uint8_t store[] = { 0x48, 0x89, 0x01 }; emit(store, 3); // mov [rcx], rax
  }
  const uint8_t movRcx3[] = { 0x48, 0xB9 }; emit(movRcx3, 2); imm64(flagAddr);
  const uint8_t movEax1[] = { 0xB8, 0x01, 0x00, 0x00, 0x00 }; emit(movEax1, 5);
  const uint8_t storeFlag[] = { 0x89, 0x01 }; emit(storeFlag, 2); // mov [rcx], eax
  const uint8_t jmpSelf[] = { 0xEB, 0xFE }; emit(jmpSelf, 2);

  if (code.size() > codeCap) { VirtualFreeEx(proc, scratch, 0, MEM_RELEASE); return false; }
  if (!wpm(proc, codeAddr, code.data(), code.size())) {
    VirtualFreeEx(proc, scratch, 0, MEM_RELEASE);
    return false;
  }

  // pick threads of the target; the probed thread goes first
  std::vector<DWORD> tids;
  {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap != INVALID_HANDLE_VALUE) {
      THREADENTRY32 te{};
      te.dwSize = sizeof(te);
      if (Thread32First(snap, &te)) {
        do {
          if (te.th32OwnerProcessID == pid) tids.push_back(te.th32ThreadID);
        } while (Thread32Next(snap, &te));
      }
      CloseHandle(snap);
    }
  }
  if (o.preferredTid) {
    tids.erase(std::remove(tids.begin(), tids.end(), o.preferredTid), tids.end());
    tids.insert(tids.begin(), o.preferredTid);
  }

  const uint64_t roundStart = nowMs();
  int tries = 0;
  bool done = false;
  for (DWORD tid : tids) {
    if (done || ++tries > 32 || nowMs() - roundStart >= o.totalMs) break;
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, tid);
    if (!th) continue;

    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(th) == (DWORD)-1) { CloseHandle(th); continue; }
    if (!GetThreadContext(th, &ctx)) { ResumeThread(th); CloseHandle(th); continue; }
    CONTEXT hacked = ctx;
    hacked.Rip = codeAddr;
    if (!SetThreadContext(th, &hacked)) {
      ResumeThread(th);
      CloseHandle(th);
      continue;
    }
    ResumeThread(th);

    uint64_t win = (tid == o.preferredTid && o.preferredMs) ? o.preferredMs : o.perThreadMs;
    uint64_t t0 = nowMs();
    uint32_t flag = 0;
    while (nowMs() - t0 < win && nowMs() - roundStart < o.totalMs) {
      if (!rpm(proc, flagAddr, &flag, 4)) {
        dlogf("hijack: tid %lu -- target process gone mid-round", tid);
        break;
      }
      if (flag) { done = true; break; }
      Sleep(3);
    }
    // the flag may have landed while we were giving up on this thread -- the
    // calls finished and it parks at jmp $, so restoring is still safe
    if (!done && rpm(proc, flagAddr, &flag, 4) && flag) done = true;

    // put the thread back where it was
    CONTEXT back = ctx;
    if (o.ntdllBase && ctx.Rip >= o.ntdllBase && ctx.Rip < o.ntdllBase + o.ntdllSize)
      back.Rax = 0; // a satisfied wait returns STATUS_SUCCESS
    if (SuspendThread(th) != (DWORD)-1) {
      SetThreadContext(th, &back);
      ResumeThread(th);
    }
    CloseHandle(th);
    if (done) {
      if (o.ranOnTid) *o.ranOnTid = tid;
      dlogf("hijack: tid %lu ran %zu call(s) in %llums", tid, n,
            (unsigned long long)(nowMs() - t0));
      break;
    }
  }

  if (done) {
    std::vector<uint8_t> blob(resultsBytes, 0);
    if (rpm(proc, resultsAddr, blob.data(), resultsBytes)) {
      for (size_t i = 0; i < n; i++) memcpy(&results[i], blob.data() + i * 8, 8);
    }
  }
  VirtualFreeEx(proc, scratch, 0, MEM_RELEASE);
  return done;
}

// ---------------------------------------------------------------- the mapper
InjectResult injectDll(DWORD pid, const uint8_t* dll, size_t size) {
  InjectResult res;

  auto dos = (const IMAGE_DOS_HEADER*)dll;
  if (size < sizeof(IMAGE_DOS_HEADER) || dos->e_magic != IMAGE_DOS_SIGNATURE) {
    res.error = "payload is not a PE image";
    return res;
  }
  auto nt = (const IMAGE_NT_HEADERS64*)(dll + dos->e_lfanew);
  if ((size_t)dos->e_lfanew + sizeof(*nt) > size || nt->Signature != IMAGE_NT_SIGNATURE ||
      nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    res.error = "payload is not a PE32+ image";
    return res;
  }
  if (!(nt->FileHeader.Characteristics & IMAGE_FILE_DLL)) {
    res.error = "payload is not a DLL";
    return res;
  }
  const uint32_t imgSize = nt->OptionalHeader.SizeOfImage;
  auto sh = (const IMAGE_SECTION_HEADER*)((const uint8_t*)&nt->OptionalHeader + nt->FileHeader.SizeOfOptionalHeader);

  HANDLE proc = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE |
                           PROCESS_QUERY_INFORMATION, FALSE, pid);
  if (!proc) {
    res.error = "could not open the game process (is it running elevated?)";
    return res;
  }

  // ---- stage the image locally (headers + sections at their virtual offsets)
  std::vector<uint8_t> staged(imgSize, 0);
  memcpy(staged.data(), dll, std::min<size_t>(nt->OptionalHeader.SizeOfHeaders, imgSize));
  for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
    if (sh[i].SizeOfRawData)
      memcpy(staged.data() + sh[i].VirtualAddress, dll + sh[i].PointerToRawData,
             std::min<size_t>(sh[i].SizeOfRawData, imgSize - sh[i].VirtualAddress));
  }

  uint8_t* remote = (uint8_t*)VirtualAllocEx(proc, nullptr, imgSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (!remote) {
    res.error = "VirtualAllocEx failed";
    CloseHandle(proc);
    return res;
  }
  res.remoteBase = remote;
  const uint64_t delta = (uint64_t)remote - (uint64_t)nt->OptionalHeader.ImageBase;

  // ---- relocations
  {
    const IMAGE_DATA_DIRECTORY& rd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (rd.Size) {
      uint8_t* p = staged.data() + rd.VirtualAddress;
      uint8_t* end = p + rd.Size;
      while (p + sizeof(IMAGE_BASE_RELOCATION) <= end) {
        auto br = (IMAGE_BASE_RELOCATION*)p;
        if (!br->SizeOfBlock) break;
        uint32_t count = (br->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / 2;
        uint16_t* e = (uint16_t*)(p + sizeof(IMAGE_BASE_RELOCATION));
        for (uint32_t i = 0; i < count; i++) {
          uint16_t type = e[i] >> 12, offs = e[i] & 0xFFF;
          if (type == IMAGE_REL_BASED_DIR64 && br->VirtualAddress + offs + 8 <= imgSize)
            *(uint64_t*)(staged.data() + br->VirtualAddress + offs) += delta;
          // type 0 = padding; the rest is x86/ARM-only
        }
        p += br->SizeOfBlock;
      }
    }
  }

  // ---- imports, resolved against the target's real module set
  RemoteModules mods = RemoteModules::snapshot(pid);
  RemoteExports exports;
  exports.setProcess(proc);
  exports.setBases(&mods);
  DWORD probeTid = 0; // thread proven to execute hijacked stubs (see runOnThread)
  DWORD tlsTid = 0;   // same, after the TlsAlloc probe round

  struct Missing { uint64_t slot; std::string dll, func; };
  std::vector<Missing> missing;
  {
    const IMAGE_DATA_DIRECTORY& id = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (id.Size) {
      auto desc = (IMAGE_IMPORT_DESCRIPTOR*)(staged.data() + id.VirtualAddress);
      for (; desc->Name; desc++) {
        const char* dllName = (const char*)staged.data() + desc->Name;
        auto names = (IMAGE_THUNK_DATA64*)(staged.data() + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto fixup = (IMAGE_THUNK_DATA64*)(staged.data() + desc->FirstThunk);
        for (int i = 0; fixup[i].u1.AddressOfData; i++) {
          std::string func;
          if (names[i].u1.Ordinal & IMAGE_ORDINAL_FLAG64)
            func = "@" + std::to_string((uint32_t)names[i].u1.Ordinal);
          else
            func = (const char*)(staged.data() + (uint32_t)names[i].u1.AddressOfData + 2); // skip the hint
          uint8_t* addr = exports.fn(dllName, func.c_str());
          if (addr) {
            fixup[i].u1.Function = (uint64_t)addr;
          } else {
            // not loaded in the target yet -- LoadLibrary phase below patches the
            // slot. A forwarder may point at a different dll: load that one.
            std::string md = exports.missDll(), mf = exports.missFunc();
            if (md.empty()) { md = dllName; mf = func; }
            missing.push_back({ (uint64_t)remote + desc->FirstThunk + (uint64_t)i * 8, md, mf });
          }
        }
      }
    }
  }

  // Missing imports: LoadLibraryA the DLL into the target (via hijack, not
  // CreateRemoteThread), then patch the individual IAT slots.
  if (!missing.empty()) {
    std::vector<std::string> need;
    {
      std::map<std::string, bool> seen;
      for (auto& m : missing) seen[m.dll] = true;
      for (auto& [d, _] : seen) need.push_back(d);
    }
    uint8_t* loadLibraryA = exports.fn("kernel32.dll", "LoadLibraryA");
    if (!loadLibraryA) {
      res.error = "cannot resolve LoadLibraryA in the target";
      CloseHandle(proc);
      return res;
    }
    std::vector<uint8_t> strBlob;
    std::vector<size_t> strOff;
    for (auto& d : need) {
      strOff.push_back(strBlob.size());
      strBlob.insert(strBlob.end(), d.begin(), d.end());
      strBlob.push_back(0);
    }
    uint8_t* scratch = (uint8_t*)VirtualAllocEx(proc, nullptr, (strBlob.size() + 0xFFF) & ~0xFFF,
                                               MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!scratch) { res.error = "scratch alloc failed"; CloseHandle(proc); return res; }
    wpm(proc, (uint64_t)scratch, strBlob.data(), strBlob.size());

    std::vector<StubCall> calls;
    for (size_t i = 0; i < need.size(); i++) calls.push_back({ (uint64_t)loadLibraryA, (uint64_t)scratch + strOff[i], 0, 0 });
    uint64_t nb = 0, nsz = 0;
    moduleRange(proc, mods, nb, nsz);
    std::vector<uint64_t> results;
    HijackOpts ho;
    ho.perThreadMs = 500;
    ho.totalMs = 6000;
    ho.ntdllBase = nb;
    ho.ntdllSize = nsz;
    ho.ranOnTid = &probeTid;
    bool ok = runOnThread(proc, pid, calls, results, ho);
    VirtualFreeEx(proc, scratch, 0, MEM_RELEASE);
    if (!ok) {
      res.error = "loading a dependency into the game timed out";
      CloseHandle(proc);
      return res;
    }

    mods = RemoteModules::snapshot(pid); // the new module is in there now
    exports.setBases(&mods);
    for (auto& m : missing) {
      if (uint8_t* addr = exports.fn(m.dll.c_str(), m.func.c_str())) wpm(proc, m.slot, &addr, 8);
      else {
        res.error = "unresolved import " + m.dll + "!" + m.func;
        CloseHandle(proc);
        return res;
      }
    }
  }

  // ---- write the image + per-section protections
  if (!wpm(proc, (uint64_t)remote, staged.data(), imgSize)) {
    res.error = "image write failed";
    CloseHandle(proc);
    return res;
  }
  for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
    DWORD prot = PAGE_READONLY;
    if (sh[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)
      prot = (sh[i].Characteristics & IMAGE_SCN_MEM_WRITE) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    else if (sh[i].Characteristics & IMAGE_SCN_MEM_WRITE) prot = PAGE_READWRITE;
    DWORD oldProt = 0;
    size_t bytes = (sh[i].Misc.VirtualSize + 0xFFF) & ~size_t(0xFFF);
    if (bytes && sh[i].VirtualAddress + bytes <= imgSize)
      VirtualProtectEx(proc, remote + sh[i].VirtualAddress, bytes, prot, &oldProt);
  }

  // ---- TLS: the image carries a TLS directory (CRT magic-statics per-thread
  // state). Give it a real slot in the target and store the index where the
  // compiler-emitted gs:[0x58] access expects it. Per-thread blocks are the
  // payload's job (grinchEntryWrap forces one for the entry thread; its Thread
  // wrapper and the swap hook make their own): the template's slot 4 is the
  // magic-static epoch 0x80000000, and a zeroed or stale recycled-slot value
  // there makes every getter fast-path past its ctor -- NULL buckets, crash.
  // The callback array itself is empty (verified on disk).
  {
    const IMAGE_DATA_DIRECTORY& tdd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (tdd.Size >= sizeof(IMAGE_TLS_DIRECTORY64) && tdd.VirtualAddress + sizeof(IMAGE_TLS_DIRECTORY64) <= imgSize) {
      auto td = (IMAGE_TLS_DIRECTORY64*)(staged.data() + tdd.VirtualAddress);
      // relocations already ran: AddressOfIndex is the mapped (remote) VA
      uint8_t* tlsAlloc = exports.fn("kernel32.dll", "TlsAlloc");
      if (tlsAlloc && td->AddressOfIndex) {
        std::vector<StubCall> calls = { { (uint64_t)tlsAlloc, 0, 0, 0 } };
        std::vector<uint64_t> results;
        uint64_t nb = 0, nsz = 0;
        moduleRange(proc, mods, nb, nsz);
        // doubles as the probe: whoever answers TlsAlloc is a thread that
        // executes -- the entry round gets it with the long window
        HijackOpts ho;
        ho.perThreadMs = 400;
        ho.totalMs = 5000;
        ho.preferredTid = probeTid;
        ho.ntdllBase = nb;
        ho.ntdllSize = nsz;
        ho.ranOnTid = &tlsTid;
        bool ran = runOnThread(proc, pid, calls, results, ho);
        if (ran && !results.empty() && results[0] != 0xFFFFFFFFull) {
          uint32_t idx = (uint32_t)results[0];
          if (wpm(proc, td->AddressOfIndex, &idx, 4))
            dlogf("mapper: tls index %u assigned at %p (callbacks %p, zero-fill %u)",
                  idx, (void*)(uint64_t)td->AddressOfIndex,
                  (void*)(uint64_t)td->AddressOfCallBacks, td->SizeOfZeroFill);
          if (idx >= 64)
            dlogf("mapper: WARNING tls index %u is an expansion slot -- compiler "
                  "gs:[0x58] access only reaches slots < 64", idx);
        } else {
          dlogf("mapper: TlsAlloc in target failed (%llu)",
                results.empty() ? 0xFFFFFFFFull : results[0]);
        }
      } else {
        dlogf("mapper: cannot fix TLS (TlsAlloc=%p AddressOfIndex=%p)",
              (void*)tlsAlloc, (void*)(uint64_t)td->AddressOfIndex);
      }
    }
  }

  // ---- run: register the unwind table (keeps C++ exceptions working), call the
  // CRT entry, wait for DllMain, then wipe the PE magic. The probed thread gets
  // the long window; the entry only ever hangs when it lands on a thread wedged
  // in a kernel wait, and the probe excludes those. Two raw-kernel32 exports of
  // ours run before the entry: grinchProbe (if the game dies and probe.log is
  // written, mapped code/IAT/relocs are proven good) and grinchGuard (a CRT-free
  // vectored exception handler that records any exception during the CRT startup
  // path -- the entry runs on the stub's private stack, which a WER dump does
  // not capture, so the guard is the only way to see a static-init fault).
  {
    uint8_t* rtlAdd = exports.fn("kernel32.dll", "RtlAddFunctionTable");
    const IMAGE_DATA_DIRECTORY& xd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    std::vector<StubCall> calls;
    if (rtlAdd && xd.Size)
      calls.push_back({ (uint64_t)rtlAdd, (uint64_t)(remote + xd.VirtualAddress),
                       xd.Size / sizeof(RUNTIME_FUNCTION), (uint64_t)remote });
    {
      // our own export table, parsed from the staged image
      const IMAGE_DATA_DIRECTORY& exd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
      if (exd.VirtualAddress && exd.Size &&
          exd.VirtualAddress + sizeof(IMAGE_EXPORT_DIRECTORY) <= imgSize) {
        auto ed = (IMAGE_EXPORT_DIRECTORY*)(staged.data() + exd.VirtualAddress);
        if (ed->NumberOfNames && ed->AddressOfNames &&
            ed->AddressOfNameOrdinals && ed->AddressOfFunctions) {
          const char* pre[] = { "grinchProbe", "grinchGuard" };
          const size_t preLen[] = { 10, 10 };
          for (int k = 0; k < 2; k++) {
            for (uint32_t i = 0; i < ed->NumberOfNames; i++) {
              uint32_t nrva = *(uint32_t*)(staged.data() + ed->AddressOfNames + 4 * i);
              uint16_t ord = *(uint16_t*)(staged.data() + ed->AddressOfNameOrdinals + 2 * i);
              if (nrva + preLen[k] > imgSize || ord >= ed->NumberOfFunctions) continue;
              if (memcmp(staged.data() + nrva, pre[k], preLen[k]) == 0) {
                uint32_t frva = *(uint32_t*)(staged.data() + ed->AddressOfFunctions + 4 * ord);
                calls.push_back({ (uint64_t)(remote + frva), 0, 0, 0 });
                dlogf("mapper: %s at +%X queued before the entry", pre[k], frva);
                break;
              }
            }
          }
        }
      }
    }
    // Prefer the payload's entry wrapper when it has one: it swallows
    // informational exceptions raised on the stub's private stack (which the
    // dispatcher would otherwise treat as fatal). Falls back to the raw entry.
    uint64_t entryWrap = 0;
    {
      const IMAGE_DATA_DIRECTORY& exd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
      if (exd.VirtualAddress && exd.Size &&
          exd.VirtualAddress + sizeof(IMAGE_EXPORT_DIRECTORY) <= imgSize) {
        auto ed = (IMAGE_EXPORT_DIRECTORY*)(staged.data() + exd.VirtualAddress);
        if (ed->NumberOfNames && ed->AddressOfNames &&
            ed->AddressOfNameOrdinals && ed->AddressOfFunctions) {
          for (uint32_t i = 0; i < ed->NumberOfNames; i++) {
            uint32_t nrva = *(uint32_t*)(staged.data() + ed->AddressOfNames + 4 * i);
            uint16_t ord = *(uint16_t*)(staged.data() + ed->AddressOfNameOrdinals + 2 * i);
            if (nrva + 15 > imgSize || ord >= ed->NumberOfFunctions) continue;
            if (memcmp(staged.data() + nrva, "grinchEntryWrap", 14) == 0) {
              uint32_t frva = *(uint32_t*)(staged.data() + ed->AddressOfFunctions + 4 * ord);
              entryWrap = (uint64_t)(remote + frva);
              dlogf("mapper: grinchEntryWrap at +%X will call the entry", frva);
              break;
            }
          }
        }
      }
    }
    uint64_t entryVa = (uint64_t)(remote + nt->OptionalHeader.AddressOfEntryPoint);
    if (entryWrap)
      calls.push_back({ entryWrap, entryVa, (uint64_t)remote, DLL_PROCESS_ATTACH });
    else
      calls.push_back({ entryVa, (uint64_t)remote, DLL_PROCESS_ATTACH, 0 });
    std::vector<uint64_t> results;
    uint64_t nb = 0, nsz = 0;
    moduleRange(proc, mods, nb, nsz);
    HijackOpts ho;
    ho.perThreadMs = 2000;
    ho.preferredMs = 10000;
    ho.totalMs = 15000;
    ho.preferredTid = tlsTid;
    ho.ntdllBase = nb;
    ho.ntdllSize = nsz;
    if (!runOnThread(proc, pid, calls, results, ho)) {
      res.error = "the DLL entry did not finish (thread hijack timed out)";
      CloseHandle(proc);
      return res;
    }
    if (!results.empty() && !results.back()) {
      res.error = "DllMain returned FALSE";
      CloseHandle(proc);
      return res;
    }
  }

  // ---- wipe the PE magic in the target: the allocation is already anonymous
  // (not in the PEB module list); now scanners won't fingerprint an image here.
  {
    static const uint16_t zero16 = 0;
    static const uint32_t zero32 = 0;
    wpm(proc, (uint64_t)remote, &zero16, 2);                // 'MZ'
    wpm(proc, (uint64_t)remote + dos->e_lfanew, &zero32, 4); // 'PE\0\0'
  }

  res.ok = true;
  dlogf("loader: injected at %p (delta %+lld)", remote, (long long)delta);
  CloseHandle(proc);
  return res;
}

} // namespace grinch::loader
