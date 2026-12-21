// Module and setting definitions shared by the compact menu and saved profiles.
#pragma once
#include "core/util.h"
#include <nlohmann/json.hpp>
#include <mutex>
#include <memory>
#include <functional>
#include <atomic>

namespace nlohmann { using json = json_abi_v3_11_3::json; }

namespace grinch {

enum class Category { Combat = 0, Visual, Movement, Utility, Options };
inline const char* categoryName(Category c) {
  static const char* names[] = {"Combat", "Visual", "Movement", "Utility", "Options"};
  return names[(int)c];
}

enum class SettingType { Bool, Float, Enum, Key, Color, Str };

struct Setting {
  std::string id, label, tooltip;
  SettingType type;
  bool b = false;
  float f = 0, min = 0, max = 100, step = 1;
  int decimals = 1;
  int i = 0;                 // enum index / int value
  int key = 0;               // GLFW keycode (GRINCH uses java AWT keys; converted at load)
  uint32_t color = 0xFFFFFFFF;
  std::string s;
  std::vector<std::string> options;

  static Setting Bool(std::string id, std::string label, bool def, std::string tt = "") {
    Setting s; s.type = SettingType::Bool; s.id = std::move(id); s.label = std::move(label); s.b = def; s.tooltip = std::move(tt); return s;
  }
  static Setting Float(std::string id, std::string label, float def, float min, float max, float step, int dec, std::string tt = "") {
    Setting s; s.type = SettingType::Float; s.id = std::move(id); s.label = std::move(label); s.f = def; s.min = min; s.max = max; s.step = step; s.decimals = dec; s.tooltip = std::move(tt); return s;
  }
  static Setting Enum(std::string id, std::string label, std::vector<std::string> opts, int def, std::string tt = "") {
    Setting s; s.type = SettingType::Enum; s.id = std::move(id); s.label = std::move(label); s.options = std::move(opts); s.i = def; s.tooltip = std::move(tt); return s;
  }
  static Setting Key(std::string id, std::string label, int def, std::string tt = "") {
    Setting s; s.type = SettingType::Key; s.id = std::move(id); s.label = std::move(label); s.key = def; s.tooltip = std::move(tt); return s;
  }
  static Setting Color(std::string id, std::string label, uint32_t def, std::string tt = "") {
    Setting s; s.type = SettingType::Color; s.id = std::move(id); s.label = std::move(label); s.color = def; s.tooltip = std::move(tt); return s;
  }
  static Setting Str(std::string id, std::string label, std::string def, std::string tt = "") {
    Setting s; s.type = SettingType::Str; s.id = std::move(id); s.label = std::move(label); s.s = std::move(def); s.tooltip = std::move(tt); return s;
  }

  // JSON value for saved configs
  void toJson(nlohmann::json& j) const;
  void fromJson(const nlohmann::json& j);
};

class Behavior;
struct GameSnapshot;
class Game;

class Module {
public:
  std::string id, name, desc;
  Category category;
  std::atomic<bool> enabled{false};
  std::vector<Setting> settings;
  std::unique_ptr<Behavior> behavior;
  int bindKey = 0; // module hotkey (from Friends/Macros style settings; 0 = none)
  bool favorite = false;
  // HUD elements (bh::hudbox): where the user dragged it (-1 = its default place), shown while
  // playing or only in the layout editor, and where and how big it was last drawn
  float hudX = -1.f, hudY = -1.f;
  bool hudPinned = true;
  float hudDrawX = 0.f, hudDrawY = 0.f, hudW = 0.f, hudH = 0.f;

  Module(std::string id_, std::string name_, std::string desc_, Category cat, std::unique_ptr<Behavior> b, std::vector<Setting> sets)
      : id(std::move(id_)), name(std::move(name_)), desc(std::move(desc_)), category(cat), behavior(std::move(b)), settings(std::move(sets)) {}

  // std::atomic deletes the implicit move; declared so modules can be registered by value.
  Module(Module&& o) noexcept
      : id(std::move(o.id)), name(std::move(o.name)), desc(std::move(o.desc)), category(o.category),
        enabled(o.enabled.load()), settings(std::move(o.settings)), behavior(std::move(o.behavior)),
        bindKey(o.bindKey), favorite(o.favorite), hudX(o.hudX), hudY(o.hudY), hudPinned(o.hudPinned),
        visibleIf(std::move(o.visibleIf)) {}
  Module& operator=(Module&& o) noexcept {
    if (this != &o) {
      id = std::move(o.id); name = std::move(o.name); desc = std::move(o.desc); category = o.category;
      enabled = o.enabled.load(); settings = std::move(o.settings); behavior = std::move(o.behavior);
      bindKey = o.bindKey; favorite = o.favorite; hudX = o.hudX; hudY = o.hudY; hudPinned = o.hudPinned;
      visibleIf = std::move(o.visibleIf);
    }
    return *this;
  }

  Setting* find(const char* sid) {
    for (auto& s : settings) if (s.id == sid) return &s;
    return nullptr;
  }
  const Setting* find(const char* sid) const {
    for (auto& s : settings) if (s.id == sid) return &s;
    return nullptr;
  }
  bool bval(const char* sid) const { const Setting* s = find(sid); return s && s->b; }
  float fval(const char* sid) const { const Setting* s = find(sid); return s ? s->f : 0.f; }
  int ival(const char* sid) const { const Setting* s = find(sid); return s ? s->i : 0; }
  int kval(const char* sid) const { const Setting* s = find(sid); return s ? s->key : 0; }
  uint32_t cval(const char* sid) const { const Setting* s = find(sid); return s ? s->color : 0xFFFFFFFFu; }
  const char* sval(const char* sid) const { const Setting* s = find(sid); return s ? s->s.c_str() : ""; }
  std::string enumVal(const char* sid) const {
    const Setting* s = find(sid);
    if (s && s->i >= 0 && s->i < (int)s->options.size()) return s->options[s->i];
    return {};
  }
  // visible iff every dependency (id,val) matches -- used for conditional settings display
  std::function<bool()> visibleIf;

  void setEnabled(bool on);
  void toggle() { setEnabled(!enabled); }
};

class ModuleManager {
public:
  std::vector<std::unique_ptr<Module>> modules;
  std::recursive_mutex mtx; // guards settings mutation across the client and rendering threads
  std::function<void(Module*)> onToggled;

  void add(Module m) {
    modules.push_back(std::make_unique<Module>(std::move(m)));
  }
  Module* byId(const char* id) const {
    for (auto& m : modules) if (m->id == id) return m.get();
    return nullptr;
  }
  Module* byName(const std::string& n) const {
    for (auto& m : modules) if (lower(m->name) == lower(n)) return m.get();
    return nullptr;
  }
  std::vector<Module*> byCategory(Category c) const {
    std::vector<Module*> out;
    for (auto& m : modules) if (m->category == c) out.push_back(m.get());
    return out;
  }
  bool isModuleEnabled(const char* id) const {
    Module* m = byId(id);
    return m && m->enabled;
  }
  void forEach(std::function<void(Module*)> fn) const {
    for (auto& m : modules) fn(m.get());
  }
};

void register_builtin_modules(ModuleManager& mm); // generated: core/module_defs.cpp
void register_port_modules(ModuleManager& mm); // generated: core/module_defs_port.cpp
void register_activity_modules(ModuleManager& mm);

} // namespace grinch
