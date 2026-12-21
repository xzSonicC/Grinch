// GRINCH core utilities: strings, filesystem, rng, time, debug logging.
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <string>
#include <string_view>
#include <vector>
#include <filesystem>
#include <algorithm>
#include <random>
#include <chrono>
#include <sstream>
#include <fstream>
#include <cstring>
#include <cstdio>
#include <cstdarg>
#include <cctype>
#include <cwctype>

namespace grinch {

namespace fs = std::filesystem;

inline std::string lower(std::string_view s) {
  std::string r(s); std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  return r;
}
inline bool contains(std::string_view hay, std::string_view needle) {
  return hay.find(needle) != std::string_view::npos;
}
inline bool startsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
inline std::vector<std::string> split(std::string_view s, char delim) {
  std::vector<std::string> out; std::string cur;
  for (char c : s) { if (c == delim) { out.push_back(cur); cur.clear(); } else cur += c; }
  if (!cur.empty()) out.push_back(cur);
  return out;
}
inline std::string trim(std::string_view s) {
  size_t a = 0, b = s.size();
  while (a < b && std::isspace((unsigned char)s[a])) a++;
  while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
  return std::string(s.substr(a, b - a));
}
inline std::string utf8ToWide(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string r(n, 0);
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), r.data(), n, nullptr, nullptr);
  return r;
}
inline std::wstring wideToUtf8(std::string_view s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring r(n, 0);
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), r.data(), n);
  return r;
}

inline uint64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline uint64_t nowUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Fast xorshift rng, seedable per usage site for stable-but-random module behavior.
struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed = 0x9E3779B97F4A7C15ull) : s(seed ? seed : 0x9E3779B97F4A7C15ull) {}
  uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
  double next01() { return (double)(next() >> 11) * (1.0 / 9007199254740992.0); }
  double range(double a, double b) { return a + (b - a) * next01(); }
  int irange(int a, int b) { return a + (int)(next01() * (b - a + 1)); }
};

// Gaussian noise (Box-Muller) for legit CPS jitter / aim smoothing noise.
inline double gauss(Rng& r, double mean, double sd) {
  double u1 = std::max(1e-9, r.next01()), u2 = r.next01();
  return mean + sd * std::sqrt(-2.0 * std::log(u1)) * std::cos(6.283185307179586 * u2);
}

// Shared app data for settings, profiles and friends.
inline fs::path dataDir() {
  wchar_t path[MAX_PATH]{};
  DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", path, MAX_PATH);
  fs::path root;
  if (length && length < MAX_PATH) {
    root = path;
  } else {
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    root = fs::path(path).parent_path();
  }

  fs::path target = root / L"Grinch";
  std::error_code error;
  if (fs::create_directories(target, error)) {
    const fs::path previous = root / L"DRIP";
    // Copy the existing user's settings once, without overwriting Grinch files.
    for (const auto* name : {L"friends.txt", L"menu.json"}) {
      fs::copy_file(previous / name, target / name, fs::copy_options::skip_existing, error);
    }
    fs::copy(previous / L"configs", target / L"configs",
             fs::copy_options::recursive | fs::copy_options::skip_existing |
                 fs::copy_options::skip_symlinks, error);
  }
  return target;
}

// Debug log -- only active when GRINCH_DEBUG=1 (zero footprint otherwise).
// Writes to %LOCALAPPDATA%\Grinch\debug.log and OutputDebugString.
inline bool grinchDebugOn() { return GetEnvironmentVariableA("GRINCH_DEBUG", nullptr, 0) != 0; }
inline void dlogf(const char* fmt, ...) {
  if (!grinchDebugOn()) return;
  char buf[2048];
  va_list ap; va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  // Only a debugger makes OutputDebugStringA useful, and one attached swallows
  // its informational raise itself. Without one the raise is pure risk: during
  // the injected entry it fires on the mapper stub's private stack, where the
  // exception dispatcher cannot resolve it benignly and kills the game.
  if (IsDebuggerPresent()) {
    OutputDebugStringA("[GRINCH] "); OutputDebugStringA(buf); OutputDebugStringA("\n");
  }
  if (FILE* f = _wfopen((dataDir() / L"debug.log").c_str(), L"a")) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d.%03d] %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, buf);
    fclose(f);
  }
}

// Delete `file` once process `pid` has exited. A running exe keeps its image
// (and any renamed copy of it) locked, so the process that maps the file hands
// the erasure to a hidden helper right before it shuts down. Leaves nothing
// behind on disk and the helper itself is gone minutes later at the latest.
inline void spawnDeleteWhenExit(DWORD pid, const std::wstring& file) {
  std::wstring escaped = file;
  for (size_t i = 0; (i = escaped.find(L'\'', i)) != std::wstring::npos; i += 2)
    escaped.insert(i, 1, L'\''); // PowerShell: '' inside '...'
  // the process image can stay briefly locked after the process object signals,
  // so retry the erase for a few seconds instead of racing it once -- and quit
  // as soon as the file is gone so no helper outlives its job
  std::wstring cmd = L"powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -Command "
                     L"\"Wait-Process -Id " + std::to_wstring(pid) +
                     L" -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 500; "
                     L"for ($i = 0; $i -lt 30; $i++) { "
                     L"if (-not (Test-Path -LiteralPath '" + escaped + L"')) { break }; "
                     L"Remove-Item -LiteralPath '" + escaped +
                     L"' -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 250 }\"";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(0);
  if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                     nullptr, nullptr, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    dlogf("util: cleanup helper waits on pid %lu for %ls", pid, file.c_str());
    dlogf("util: helper cmd: %ls", cmd.c_str());
  } else {
    dlogf("util: cleanup helper spawn failed for %ls (err=%lu)", file.c_str(), GetLastError());
  }
}

inline std::string readFile(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return {};
  std::ostringstream ss; ss << f.rdbuf();
  return ss.str();
}
inline bool writeFile(const fs::path& p, std::string_view data) {
  std::error_code ec; fs::create_directories(p.parent_path(), ec);
  FILE* f = nullptr; fopen_s(&f, p.string().c_str(), "wb");
  if (!f) return false;
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
  return true;
}

} // namespace grinch
