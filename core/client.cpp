// GRINCH Client implementation (see core/client.h).
#include "core/client.h"
#include "modules/managers.h"
#include <mutex>

namespace grinch {

Client& Client::get() {
  static Client c;
  return c;
}

// ---------------------------------------------------------------- friends (core-owned)
FriendList friends;
void FriendList::load() {
  std::string data = readFile(dataDir() / "friends.txt");
  for (auto& line : split(data, '\n')) {
    std::string t = trim(line);
    if (!t.empty()) names.push_back(t);
  }
}
void FriendList::save() const {
  std::string data;
  for (auto& n : names) data += n + "\n";
  writeFile(dataDir() / "friends.txt", data);
}

// ---------------------------------------------------------------- config files
static fs::path configsDir() {
  fs::path d = dataDir() / "configs";
  std::error_code ec;
  fs::create_directories(d, ec);
  return d;
}

// Obfuscation (not crypto): XOR stream keyed by the config name so every file differs.
static void obfuscate(std::string& data, const std::string& name) {
  uint64_t seed = 0x9E3779B97F4A7C15ull ^ 0xD21AC0FFEE12D00Dull;
  for (char c : name) seed = seed * 31ull + (uint8_t)c;
  Rng r(seed);
  for (size_t i = 0; i < data.size(); i++) data[i] = (char)((uint8_t)data[i] ^ (uint8_t)(r.next() >> 33));
}

static std::string safeName(const std::string& n) {
  std::string out;
  for (char c : n) if (std::isalnum((unsigned char)c) || c == ' ' || c == '_' || c == '-') out += c;
  if (out.empty()) out = "default";
  return out;
}

static nlohmann::json settingValueJson(const Setting& s) {
  switch (s.type) {
    case SettingType::Bool: return s.b;
    case SettingType::Float: return s.f;
    case SettingType::Enum: return s.i;
    case SettingType::Key: return s.key;
    case SettingType::Color: return s.color;
    case SettingType::Str: return s.s;
  }
  return nullptr;
}
static void applySettingValue(Setting& s, const nlohmann::json& v) {
  switch (s.type) {
    case SettingType::Bool: if (v.is_boolean()) s.b = v.get<bool>(); break;
    case SettingType::Float: if (v.is_number()) s.f = v.get<float>(); break;
    case SettingType::Enum: if (v.is_number()) s.i = v.get<int>(); break;
    case SettingType::Key: if (v.is_number()) s.key = v.get<int>(); break;
    case SettingType::Color: if (v.is_number()) s.color = v.get<uint32_t>(); break;
    case SettingType::Str: if (v.is_string()) s.s = v.get<std::string>(); break;
  }
}

// ---------------------------------------------------------------- lifecycle
bool Client::init(Game* game) {
  if (inited) return true;
  game_ = game;
  renderThreadId = std::this_thread::get_id();
  register_builtin_modules(mm_);
  register_port_modules(mm_);
  register_activity_modules(mm_);
  friends.load();
  loadConfig("default");
  currentConfig = "default";
  inited = true;
  dlogf("client: %zu modules registered", mm_.modules.size());
  return true;
}

void Client::shutdown() {
  if (!inited) return;
  saveConfig(currentConfig);
  for (auto& m : mm_.modules)
    if (m->enabled) m->setEnabled(false);
  if (Game* activeGame = game()) activeGame->updateJump(UINT64_MAX, keyDown(keys::K_SPACE));
  friends.save();
  inited = false;
}

void Client::setWorldModulesAvailable(bool available) {
  if (worldModulesAvailable_ == available) return;
  worldModulesAvailable_ = available;
  if (!available) {
    snap_ = {};
    manualClick_.store(false);
  }
}

// ---------------------------------------------------------------- input
void Client::handleKey(int glfwKey, bool down, bool gameInput) {
  if (glfwKey <= 0 || glfwKey >= 512) return;
  bool was = keys_[glfwKey];
  keys_[glfwKey] = down;
  if (!down || was) return; // only fresh presses below
  lastKey.store(glfwKey);   // bind-capture reads this even while the menu is open
  keySeq.fetch_add(1);

  if (glfwKey == menuKey) {
    toggleMenu();
    return;
  }
  // no bind toggles for keystrokes aimed at the menu (search box, bind picker):
  // the input hook sets gameInput=false for those. In External mode this is the
  // game-focused test, so binds fire while playing even with the menu window up.
  if (!gameInput) return;

  // module hotkeys (bindKey set via the menu)
  for (auto& m : mm_.modules)
    if (m->bindKey == glfwKey && m->bindKey) setModuleEnabled(m.get(), !m->enabled.load());
}

bool Client::handleMouseButton(int button, bool down) {
  if (button >= 0 && button < 3) mouse_[button].store(down);
  // The external input hook forwards clicks while Minecraft has focus, even
  // when the desktop menu is open.
  if (gameplayPaused() || !inited) return true;
  // your own left click counts as an attack for every module (reference: the
  // attack event fires for manual hits too): Shield Breaker On Hit, Re-Mace, combo
  // tracking. Resolved on the render thread (this can be the input hook thread).
  if (button == 0 && down && !snap_.onScreen) manualClick_.store(true);
  swallowNextClick.store(false);
  std::lock_guard<std::recursive_mutex> lk(mm_.mtx);
  for (auto& m : mm_.modules)
    if (m->behavior) { bh::invq::setActiveModule(m.get()); m->behavior->onMouseButton(*m, button, down, snap_); }
  bh::invq::setActiveModule(nullptr);
  // A behavior called swallowClick() while handling this event: drop it from the game.
  return !swallowNextClick.load();
}

// ---------------------------------------------------------------- module control
void Client::setModuleEnabled(Module* m, bool on) {
  if (!m || m->enabled.load() == on) return;
  if (inited && std::this_thread::get_id() != renderThreadId) {
    // called from the menu thread -> run on the render thread so behaviors see valid JNI state
    std::string id = m->id;
    if (game_) {
      game_->executeOnGameThread([id, on] { client().setModuleEnabled(client().mm().byId(id.c_str()), on); });
      return;
    }
  }
  m->setEnabled(on); // fires behavior onEnable/onDisable
  notify(m->name + (on ? " enabled" : " disabled"), on ? theme::GREEN : 0xFF777777u, 2.f);
  scheduleSave();
}

void Client::notify(const std::string& text, uint32_t color, float life) {
  notifications.push_back({text, color, nowMs(), life});
  if (notifications.size() > 10) notifications.pop_front();
}

// ---------------------------------------------------------------- frame pipeline
void Client::frame(DrawList& dl, int /*displayWidth*/, int /*displayHeight*/) {
  if (!inited) return;

  // fps (EMA over frame intervals)
  const uint64_t now = nowUs();
  if (lastFrameUs && now > lastFrameUs) {
    double inst = 1e6 / (double)(now - lastFrameUs);
    fpsEma = fpsEma < 1.0 ? inst : fpsEma * 0.9 + inst * 0.1;
  }
  lastFrameUs = now;
  fps = (int)(fpsEma + 0.5);
  frameCount++;

  // snapshot (mode-provided builder)
  snap_.time = nowMs();
  snap_.fps = fps;
  if (snapProvider) snapProvider(snap_);

  // menu open/close transitions
  bool menu = menuOpen.load();
  if (menu != menuWasOpen) {
    menuWasOpen = menu;
    if (onMenuToggled) onMenuToggled(menu);
  }

  // prune notifications
  uint64_t t = nowMs();
  while (!notifications.empty() && (double)(t - notifications.front().born) > notifications.front().life * 1000.0)
    notifications.pop_front();

  // debounced config save
  if (saveDirty && t >= saveAtMs) {
    saveDirty = false;
    saveConfig(currentConfig);
  }

  // ---- behaviors ----
  {
    std::lock_guard<std::recursive_mutex> lk(mm_.mtx);

    game_->updateJump(nowMs(), keyDown(keys::K_SPACE));

    // managers (see modules/managers.h): shared target/attacker bookkeeping and
    // lapsed hotbar-hold reverts run before the behaviors that consult them.
    if (manualClick_.exchange(false)) // a manual hit on whatever the crosshair holds
      if (uint64_t h = game_->crosshairEntity()) bh::registerAttack(h);
    bh::tgt::beginFrame(snap_);
    bh::atk::trackShields(snap_);
    bh::pops::track(snap_);
    bh::invq::housekeep(*game_, snap_);

    // frame pass: every frame, all modules (behaviors gate on m.enabled themselves)
    // (each call is tagged with its module so the hotbar manager knows who asks)
    for (auto& m : mm_.modules)
      if (m->behavior) { bh::invq::setActiveModule(m.get()); m->behavior->frame(*m, *game_, snap_); }

    // tick pass: ~20 Hz, enabled modules only
    if (now - lastTickUs >= 50000ull) {
      lastTickUs = now;
      bh::clickq::tick(*game_, snap_); // queued inventory clicks (reference PacketQueue)
      for (auto& m : mm_.modules)
        if (m->behavior && m->enabled.load()) { bh::invq::setActiveModule(m.get()); m->behavior->tick(*m, *game_, snap_); }
    }
    bh::invq::setActiveModule(nullptr);

    for (auto& m : mm_.modules)
      if (m->behavior) m->behavior->draw2D(*m, snap_, dl);
    // toasts show even with the HUD off; an enabled HUD can hide them and scales them
    Module* hud = mm_.byId("hud");
    bool hudOn = hud && hud->enabled.load();
    if (!hudOn || hud->bval("hud-notifications"))
      bh::drawNotifications(snap_, dl, hudOn ? hud->fval("hud-scale") : 1.f);

    // rotation manager: the single setRotation of the frame when any module
    // submitted a desired rotation (highest priority, last submission wins ties)
    bh::rot::apply(*game_, snap_);
  }
}

// ---------------------------------------------------------------- configs
void Client::scheduleSave() {
  saveDirty = true;
  saveAtMs = nowMs() + 2000; // 2s debounce
}

void Client::saveConfig(const std::string& name) {
  nlohmann::json j;
  j["menuKey"] = menuKey;
  std::lock_guard<std::recursive_mutex> lk(mm_.mtx);
  nlohmann::json jm = nlohmann::json::object();
  for (auto& m : mm_.modules) {
    nlohmann::json e;
    e["on"] = m->enabled.load();
    if (m->bindKey) e["bind"] = m->bindKey;
    if (m->favorite) e["fav"] = true;
    if (m->hudX >= 0.f) { e["hx"] = m->hudX; e["hy"] = m->hudY; }
    if (!m->hudPinned) e["pin"] = false;
    nlohmann::json js = nlohmann::json::object();
    for (auto& s : m->settings) js[s.id] = settingValueJson(s);
    e["s"] = std::move(js);
    jm[m->id] = std::move(e);
  }
  j["modules"] = std::move(jm);
  std::string data = j.dump();
  obfuscate(data, name);
  writeFile(configsDir() / (safeName(name) + ".cfg"), data);
}

bool Client::loadConfig(const std::string& name) {
  std::string data = readFile(configsDir() / (safeName(name) + ".cfg"));
  if (data.empty()) return false;
  obfuscate(data, name);
  nlohmann::json j;
  try {
    j = nlohmann::json::parse(data);
  } catch (...) {
    dlogf("config '%s' parse failed", name.c_str());
    return false;
  }
  std::lock_guard<std::recursive_mutex> lk(mm_.mtx);
  if (j.contains("menuKey") && j["menuKey"].is_number()) menuKey = j["menuKey"].get<int>();
  if (!j.contains("modules") || !j["modules"].is_object()) return false;
  for (auto& [id, e] : j["modules"].items()) {
    Module* m = mm_.byId(id.c_str());
    if (!m) continue;
    if (e.contains("bind") && e["bind"].is_number()) m->bindKey = e["bind"].get<int>();
    m->favorite = e.contains("fav") && e["fav"].is_boolean() && e["fav"].get<bool>();
    bool placed = e.contains("hx") && e["hx"].is_number() && e.contains("hy") && e["hy"].is_number();
    m->hudX = placed ? e["hx"].get<float>() : -1.f;
    m->hudY = placed ? e["hy"].get<float>() : -1.f;
    m->hudPinned = !(e.contains("pin") && e["pin"].is_boolean()) || e["pin"].get<bool>();
    if (e.contains("s") && e["s"].is_object())
      for (auto& [sid, v] : e["s"].items())
        if (Setting* s = m->find(sid.c_str())) applySettingValue(*s, v);
    if (e.contains("on") && e["on"].is_boolean() && e["on"].get<bool>()) m->setEnabled(true);
  }
  return true;
}

bool Client::deleteConfig(const std::string& name) {
  std::error_code ec;
  return fs::remove(configsDir() / (safeName(name) + ".cfg"), ec); // remove() returns bool here
}

std::vector<std::string> Client::listConfigs() {
  std::vector<std::string> out;
  std::error_code ec;
  for (auto& entry : fs::directory_iterator(configsDir(), ec)) {
    if (!entry.is_regular_file()) continue;
    std::string f = entry.path().filename().string();
    if (f.size() > 4 && f.substr(f.size() - 4) == ".cfg")
      out.push_back(f.substr(0, f.size() - 4));
  }
  std::sort(out.begin(), out.end());
  return out;
}

} // namespace grinch
