// GRINCH Client: the shared orchestration layer every mode drives.
//   - owns the ModuleManager + the live GameSnapshot
//   - runs the per-frame pipeline: snapshot -> behavior frame pass -> 20 Hz tick pass -> draw2D
//   - input state (GLFW keys), module hotkeys, menu toggle, notifications
//   - config persistence (XOR-obfuscated JSON in %LOCALAPPDATA%\Grinch\configs)
//
// The mode bootstrap (internal DLL / Fabric mod / external exe) provides:
//   Client::init(game)                      -- its Game implementation
//   Client::setSnapshotProvider(fn)         -- how snapshots get built
//   Client::onMenuToggled                  -- e.g. internal releases the game cursor
// and then calls Client::frame(drawList) once per rendered frame on its render thread.
#pragma once
#include "core/module.h"
#include "core/game.h"
#include "core/behaviors.h"
#include "core/friends.h"
#include "core/theme.h"
#include "core/keys.h"
#include "core/util.h"
#include <atomic>
#include <deque>
#include <functional>
#include <thread>

namespace grinch {

struct Notification {
  std::string text;
  uint32_t color = theme::ACCENT; // 0xAARRGGBB
  uint64_t born = 0;              // nowMs
  float life = 3.f;               // seconds
};

class Client {
public:
  static Client& get();

  // ---- lifecycle (render thread) ----
  bool init(Game* game);   // registers the 44 modules + loads the default config
  void shutdown();         // disables modules, saves config + friends

  ModuleManager& mm() { return mm_; }
  Game* game() { return worldModulesAvailable() ? game_ : nullptr; }
  const GameSnapshot& snap() const { return snap_; }
  void setWorldModulesAvailable(bool available);
  bool worldModulesAvailable() const { return worldModulesAvailable_; }

  // ---- per-frame pipeline (render thread only) ----
  void frame(DrawList& dl, int displayWidth = 0, int displayHeight = 0);

  // Installed by the mode: fills the snapshot (internal: mc::buildSnapshot; external: agent data).
  void setSnapshotProvider(std::function<void(GameSnapshot&)> p) { snapProvider = std::move(p); }
  // Called when the menu opens/closes (internal: release/grab the game cursor). Runs on render thread.
  std::function<void(bool open)> onMenuToggled;

  // ---- menu state ----
  std::atomic<bool> menuOpen{false};
  int menuKey = keys::K_RIGHT_SHIFT; // persisted in configs
  void setMenuOpen(bool open) { menuOpen.store(open); }
  void toggleMenu() { menuOpen.store(!menuOpen.load()); }
  std::atomic<bool> hudEditing{false}; // the Quality of Life screen is up: HUD elements can be dragged
  std::atomic<bool> menuBackdropControl{false}; // this mode draws the menu's background itself (internal)

  // The in-game menu pauses gameplay modules. The external window leaves them active.
  std::atomic<bool> menuGatesGameplay{true};
  void setMenuGatesGameplay(bool on) { menuGatesGameplay.store(on); }
  bool gameplayPaused() const { return menuOpen.load() && menuGatesGameplay.load(); }

  // The active frontend handles a request to shut down Grinch.
  std::atomic<bool> shutdownAvailable{false};
  std::atomic<bool> shutdownRequested{false};
  void requestShutdown() { shutdownRequested.store(true); }

  // ---- input (from the mode's input hook; GLFW keycodes) ----
  bool keyDown(int glfwKey) const { return glfwKey > 0 && glfwKey < 512 && keys_[glfwKey]; }
  // state + menu key + module hotkeys. `gameInput` is true when this press is
  // genuine in-game input (not keystrokes typed into the menu): only then do
  // module bind keys toggle. Key state and bind-capture (lastKey) update
  // regardless, so the menu's bind picker still sees keys while it's open. The
  // input hook decides gameInput -- in External mode the menu is a separate
  // window, so binds must work while the game is focused even with it open.
  void handleKey(int glfwKey, bool down, bool gameInput = true);
  // In-game clicks (menu closed). Returns false when a behavior wants the click
  // swallowed from the game (it re-issues the action itself); the input hook
  // should drop the message in that case. Mouse state is tracked either way.
  bool handleMouseButton(int button, bool down);
  // Behaviors call this from onMouseButton to eat the current click.
  void swallowClick() { swallowNextClick.store(true); }
  // Last fresh key press (for bind-capture UIs): key code + a bumping sequence number.
  std::atomic<int> lastKey{0};
  std::atomic<uint64_t> keySeq{0};
  // Mouse buttons (0=left, 1=right, 2=middle), updated by handleMouseButton.
  std::atomic<bool> mouse_[3]{false, false, false};
  bool mouseDown(int b) const { return b >= 0 && b < 3 && mouse_[b].load(); }

  // ---- module control (thread-safe; routes to the render thread) ----
  void setModuleEnabled(Module* m, bool on);
  void setModuleEnabled(const char* id, bool on) { setModuleEnabled(mm().byId(id), on); }

  // ---- notifications (HUD module renders these) ----
  void notify(const std::string& text, uint32_t color = theme::ACCENT, float life = 3.f);
  std::deque<Notification> notifications;

  // ---- configs ----
  void saveConfig(const std::string& name);
  bool loadConfig(const std::string& name);   // also fires onEnable for enabled modules
  bool deleteConfig(const std::string& name);
  std::vector<std::string> listConfigs();
  std::string currentConfig = "default";
  void scheduleSave(); // debounced save of the current config

  // ---- status ----
  int fps = 0;
  uint64_t frameCount = 0;
  bool inGame() const { return snap_.inGame; }
  bool menuVisible() const { return menuOpen.load(); }
  std::thread::id renderThreadId{};

private:
  Client() = default;
  ModuleManager mm_;
  Game* game_ = nullptr;
  GameSnapshot snap_;
  std::function<void(GameSnapshot&)> snapProvider;
  bool keys_[512] = {};
  std::atomic<bool> swallowNextClick{false};
  std::atomic<bool> manualClick_{false}; // left click seen by the input hook (render thread registers it)
  bool menuWasOpen = false;
  bool inited = false;
  bool worldModulesAvailable_ = true;
  double fpsEma = 0;
  uint64_t lastFrameUs = 0, lastTickUs = 0;
  bool saveDirty = false;
  uint64_t saveAtMs = 0;
};

inline Client& client() { return Client::get(); }

} // namespace grinch
