// GRINCH behaviors: per-module logic. Registered by module id; created via Behavior::create(id).
// Behaviors run on the render/game thread each frame with a fresh snapshot + action layer.
#pragma once
#include "core/game.h"
#include "core/module.h"
#include <unordered_map>

namespace grinch {

class ModuleManager;

class Behavior {
public:
  virtual ~Behavior() = default;
  virtual void onEnable(Module& m) {}
  virtual void onDisable(Module& m) {}
  // Runs at ~20 Hz while enabled (logic that doesn't need per-frame precision).
  virtual void tick(Module& m, Game& game, const GameSnapshot& snap) {}
  // Runs every frame regardless of enabled state (for render-side hooks).
  virtual void frame(Module& m, Game& game, const GameSnapshot& snap) {}
  // 2D overlay draw pass (ImGui draw list available); called even when disabled (for visuals check enabled themselves).
  virtual void draw2D(Module& m, const GameSnapshot& snap, struct DrawList& dl) {}
  // A raw mouse button was pressed in-game (for friends middle-click etc.)
  virtual void onMouseButton(Module& m, int button, bool down, const GameSnapshot& snap) {}
  // Another module is about to hit `target` (see atk::moduleHit).
  // 0 = go ahead, 1 = this behavior sent the hit itself, 2 = hold the hit for now.
  virtual int takeHit(Module& m, Game& game, const GameSnapshot& snap, const EntityInfo& target) { return 0; }

  // ---- factory ----
  using Factory = std::function<std::unique_ptr<Behavior>()>;
  static std::unordered_map<std::string, Factory>& registry();
  static bool registerBehavior(const std::string& id, Factory f) { registry()[id] = std::move(f); return true; }
  static std::unique_ptr<Behavior> create(const std::string& id) {
    auto& r = registry();
    auto it = r.find(id);
    return it != r.end() ? it->second() : std::make_unique<Behavior>();
  }
};

#define GRINCH_BEHAVIOR(cls, idstr) \
  struct cls : public grinch::Behavior { \
    static std::unique_ptr<grinch::Behavior> make() { return std::make_unique<cls>(); } \
    static bool registered_; \
  }; \
  bool cls::registered_ = (grinch::Behavior::registerBehavior(idstr, cls::make), true)

// A tiny draw abstraction so behaviors don't depend on ImGui directly (overlay/D3D can implement too).
struct DrawList {
  // All coordinates are in screen space; all colors are 0xAARRGGBB (theme.h).
  std::function<void(Vec2 a, Vec2 b, uint32_t color, float thickness)> line;
  std::function<void(Vec2 a, Vec2 b, Vec2 c, uint32_t color)> triangleFilled;
  std::function<void(Vec2 tl, Vec2 br, uint32_t color, float rounding)> rectFilled;
  std::function<void(Vec2 tl, Vec2 br, uint32_t color, float thickness, float rounding)> rectOutline;
  std::function<void(Vec2 center, float radius, uint32_t color, int segments, float thickness)> circle;
  std::function<void(Vec2 center, float radius, uint32_t fillColor, uint32_t lineColor, int segments)> circleFilled;
  std::function<void(Vec2 pos, const std::string& text, uint32_t color, float size)> text;
  std::function<Vec2(const std::string& text, float size)> textSize;
  std::function<void(Vec2 a, Vec2 centerCtrl, Vec2 b, uint32_t color, float thickness)> bezier;
};

} // namespace grinch
