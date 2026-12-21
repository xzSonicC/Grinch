// Agent attach watchdog: finds the game JVM, drops the embedded agent jar to
// %TEMP% under a random name, and spawns a short-lived javaw helper that uses
// the JDK's own attach API (VirtualMachine.loadAgent) to load it. Re-attaches
// when a new game process appears. The jar is deleted best-effort (the JVM may
// keep it open for a while; random names make leftovers anonymous either way).
#include "desktop/desktop.h"
#include "core/util.h"

#include <shellapi.h>
#include <shlobj.h>
#include <thread>
#include <atomic>

namespace grinch::desktop {

static std::atomic<bool> g_attachRun{false};

// javaw.exe: prefer the JDK the game runs on, then anything on PATH.
static std::wstring findJavaw() {
  const wchar_t* cands[] = {
    L"C:\\Program Files\\Zulu\\zulu-21\\bin\\javaw.exe",
    L"C:\\Program Files\\Java\\zulu-21\\bin\\javaw.exe",
    L"C:\\Program Files\\Eclipse Adoptium\\jdk-21\\bin\\javaw.exe",
  };
  for (const wchar_t* c : cands)
    if (GetFileAttributesW(c) != INVALID_FILE_ATTRIBUTES) return c;
  wchar_t path[MAX_PATH];
  if (SearchPathW(nullptr, L"javaw.exe", nullptr, MAX_PATH, path, nullptr)) return path;
  return {};
}

static std::wstring tempJarPath() {
  wchar_t dir[MAX_PATH];
  if (!GetTempPathW(MAX_PATH, dir)) wcscpy_s(dir, L".");
  Rng r((uint64_t)nowUs());
  wchar_t name[64];
  static const wchar_t* hex = L"0123456789abcdef";
  for (int i = 0; i < 16; i++) name[i] = hex[r.irange(0, 15)];
  name[16] = 0;
  std::wstring p(dir);
  return p + L"tmp-" + name + L".jar";
}

static bool dropAgentJar(const std::wstring& path) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD wrote = 0;
  BOOL ok = WriteFile(f, grinch_agent_jar, grinch_agent_jar_size, &wrote, nullptr);
  CloseHandle(f);
  return ok && wrote == grinch_agent_jar_size;
}

static bool spawnAttachHelper(const std::wstring& javaw, DWORD pid, const std::wstring& jar, int port) {
  std::wstring cmd = L"\"" + javaw + L"\" -cp \"" + jar + L"\" grinch.agent.Attach " +
                    std::to_wstring(pid) + L" \"" + jar + L"\" port=" + std::to_wstring(port);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(0);
  BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi);
  if (!ok) return false;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

void startAttachThread(int agentPort) {
  if (g_attachRun.exchange(true)) return;
  std::thread([agentPort] {
    DWORD lastPid = 0;
    std::wstring lastJar;
    while (!g_state.closing) {
      // started for one game (the loader's --pid): when that game closes or
      // crashes, so do we -- an engine used to sit in "waiting for game..."
      // forever, leaving its temp copy behind
      if (g_state.wantPid) {
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, g_state.wantPid);
        bool gone = !h || WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
        if (h) CloseHandle(h);
        if (gone) {
          dlogf("external: game pid %lu is gone -- engine exits", g_state.wantPid);
          g_state.closing = true;
          break;
        }
      }
      DWORD pid = 0;
      HWND gw = findGameWindowPid(g_state.wantPid, &pid);
      if (!gw || !pid) {
        g_state.status = L"waiting for game...";
        Sleep(2000);
        continue;
      }
      if (g_state.gameHwnd.load() != gw) {
        g_state.gameHwnd = gw;
        dlogf("external: game window %p pid %lu", gw, pid);
      }
      // the game may start after us or restart: re-attach on a new pid
      if (pid != lastPid) {
        g_state.status = L"attaching agent...";
        std::wstring javaw = findJavaw();
        if (javaw.empty()) {
          g_state.status = L"javaw not found";
        } else {
          std::wstring jar = tempJarPath();
          if (!dropAgentJar(jar)) {
            g_state.status = L"agent drop failed";
          } else if (spawnAttachHelper(javaw, pid, jar, agentPort)) {
            // the GAME holds the jar open until it exits, so wait on the game (not
            // on us): the jar is erased whenever the game closes, even if we die first
            spawnDeleteWhenExit(pid, jar);
            g_state.status = L"agent attached";
            dlogf("external: attach helper spawned (pid %lu port %d)", pid, agentPort);
            lastPid = pid;
            lastJar = jar;
          } else {
            g_state.status = L"attach spawn failed";
          }
        }
      }
      Sleep(2000);
    }
    // the jar waiter spawned at attach (on the game pid) erases it once the game
    // lets go; this only catches the case where the game already exited
    if (!lastJar.empty()) DeleteFileW(lastJar.c_str());
  }).detach();
}

} // namespace grinch::desktop
