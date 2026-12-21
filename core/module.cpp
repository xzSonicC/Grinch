#include "core/module.h"
#include "core/behaviors.h"

namespace grinch {

void Setting::toJson(nlohmann::json& j) const {
  j["id"] = id;
  j["label"] = label;
  j["tooltip"] = tooltip;
  switch (type) {
    case SettingType::Bool: j["t"] = "bool"; j["v"] = b; break;
    case SettingType::Float: j["t"] = "slider"; j["v"] = f; j["min"] = min; j["max"] = max; j["step"] = step; j["dec"] = decimals; break;
    case SettingType::Enum: j["t"] = "enum"; j["v"] = i; j["opts"] = options; break;
    case SettingType::Key: j["t"] = "keybind"; j["v"] = key; break;
    case SettingType::Color: j["t"] = "color"; j["v"] = color; break;
    case SettingType::Str: j["t"] = "text"; j["v"] = s; break;
  }
}

void Setting::fromJson(const nlohmann::json& j) {
  switch (type) {
    case SettingType::Bool: if (j.contains("v")) b = j["v"].get<bool>(); break;
    case SettingType::Float: if (j.contains("v")) f = j["v"].get<float>(); break;
    case SettingType::Enum: if (j.contains("v")) i = j["v"].get<int>(); break;
    case SettingType::Key: if (j.contains("v")) key = j["v"].get<int>(); break;
    case SettingType::Color: if (j.contains("v")) color = j["v"].get<uint32_t>(); break;
    case SettingType::Str: if (j.contains("v")) s = j["v"].get<std::string>(); break;
  }
}

void Module::setEnabled(bool on) {
  if (enabled == on) return;
  enabled = on;
  if (behavior) {
    if (on) behavior->onEnable(*this);
    else behavior->onDisable(*this);
  }
}

std::unordered_map<std::string, Behavior::Factory>& Behavior::registry() {
  static std::unordered_map<std::string, Factory> r;
  return r;
}

} // namespace grinch
