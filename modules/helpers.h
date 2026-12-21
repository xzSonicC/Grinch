// GRINCH behavior toolkit: shared state + predicates + targeting + draw helpers used by all module behaviors.
// Runs on the render/game thread only (Client::frame), so no locking is needed here.
#pragma once
#include "core/client.h"
#include "core/theme.h"
#include "core/keys.h"

namespace grinch::bh {

// ---------------------------------------------------------------- HUD elements
// Anything on screen the user can drag in the Quality of Life screen. Each one asks for its
// place here every frame and tells how big it is: the menu's drag handles read that back.
namespace hudbox {
inline bool shown(const Module& m) { return m.hudPinned || client().hudEditing.load(); }
inline Vec2 place(Module& m, const GameSnapshot& s, float w, float h, float defX, float defY) {
  float x = m.hudX >= 0.f ? m.hudX : defX, y = m.hudY >= 0.f ? m.hudY : defY;
  x = std::max(0.f, std::min(x, std::max(0.f, (float)s.windowW - w)));
  y = std::max(0.f, std::min(y, std::max(0.f, (float)s.windowH - h)));
  m.hudDrawX = x; m.hudDrawY = y; m.hudW = w; m.hudH = h;
  return Vec2(x, y);
}
} // namespace hudbox
// The GUI Theme hue (Settings), for what the HUD draws.
inline float guiHue() {
  Module* o = client().mm().byId("options");
  return o ? o->fval("options-gui-hue") : theme::kDefaultHue;
}

// ---------------------------------------------------------------- shared combat state
struct CombatShared {
  uint64_t attackAtMs = 0;    // when we last attacked (set by auto-clicker/triggerbot/friends of combat)
  uint64_t attackHandle = 0; // handle of the entity we last attacked
  int comboHits = 0;          // consecutive hits on attackHandle
  uint64_t lastHurtMs = 0;   // when self last took a fresh hit
  uint64_t followUpAtMs = 0; // when a module last sent a follow-up swing (see registerFollowUp)
};
CombatShared& combat();
void registerAttack(uint64_t handle); // update combo tracking + shared attack state
// A module's extra swing on top of a hit that already landed (Shield Breaker 2):
// it restarts the cooldown and the swing gate, but is not a new hit, so nothing
// that reacts to fresh hits (combos, Breach Swap, On Hit triggers) fires on it.
void registerFollowUp();
inline uint64_t lastSwingMs() {
  return combat().attackAtMs > combat().followUpAtMs ? combat().attackAtMs : combat().followUpAtMs;
}

// Anti-bot marks (set by the anti-bot behavior, read everywhere).
bool isBotMarked(uint64_t handle);
void setBotMark(uint64_t handle, bool bot);

// Backtrack history (tracked per frame; render state composes the backtrack module + reach ticks).
void trackPosition(uint64_t handle, const Vec3& pos);   // call every frame per entity
Vec3  backtrackedPos(uint64_t handle, float delayMs, const Vec3& fallback);
bool  backtrackActive();
float backtrackDelay();

// Fake-lag state (set by the fake-lag behavior; read by timer require-lag).
bool fakeLagging();
void setFakeLagging(bool on);

// Reach live values (from the reach module settings).
float reachHitboxExpand();   // reach-hitboxes while reach is enabled
float reachLimit();          // effective max interaction range
void  setReachCurrent(float blocks); // Reach: the reference-style per-attack randomized roll
float reachCurrent();        // the live roll (< 0 = none yet; reachLimit falls back)

// Misplace offset for an entity (0 when misplace is off / out of range).
Vec3 misplaceOffset(const GameSnapshot& s, const EntityInfo& e);

// Effective render/aim position: backtracked + misplaced.
Vec3 effPos(const GameSnapshot& s, const EntityInfo& e);

// Hit-select gate: true when attacking this entity is allowed right now.
bool hitSelectAllows(const GameSnapshot& s, uint64_t handle, bool* fakeSwing);

// ---------------------------------------------------------------- predicates
bool holdingWeaponX(const GameSnapshot& s);   // weapons (+ axes when options says so)
bool holdingTool(const GameSnapshot& s);       // pickaxe / axe / shovel / hoe
bool holdingBow(const GameSnapshot& s);

// General enemy filter: alive, not friend/teammate (per module settings), not bot.
bool isEnemyOf(const GameSnapshot& s, const EntityInfo& e, bool forVisuals);

// Team / friend colors for visuals.
uint32_t entityColor(const GameSnapshot& s, const EntityInfo& e, uint32_t enemyColorOverride);

// ---------------------------------------------------------------- targeting
const EntityInfo* byHandle(const GameSnapshot& s, uint64_t handle);
// Best target within fovDeg (angle from the crosshair) + range, honoring filters.
// sort: "" = crosshair then close (default), "Closest", "Crosshair", "Lowest HP",
// "Lowest Armor". Players must pass friends/teams; mobs and crystals only
// need to be alive (when `type` admits them).
const EntityInfo* bestTarget(const GameSnapshot& s, const std::string& type, float range,
                             float fovDeg, bool invisibles, uint64_t preferHandle = 0,
                             const std::string& sort = "");
// Aim point on an entity ("Center" = chest, "Adaptive" = closest point of hitbox to us).
Vec3 aimPoint(const GameSnapshot& s, const EntityInfo& e, bool adaptive);

// ---------------------------------------------------------------- geometry / draw
inline bool w2s(const GameSnapshot& s, const Vec3& world, Vec2& out) {
  return s.camera().worldToScreen(world, out);
}
Box3 entBox(const EntityInfo& e, float expand);
// 2D hull of the projected 8 corners (false when fully behind camera).
bool projBox(const GameSnapshot& s, const Box3& b, Vec2& tl, Vec2& br);
// 3D wireframe (12 edges) of a projected box.
void drawBox3D(struct DrawList& dl, const GameSnapshot& s, const Box3& b,
               uint32_t color, float thickness);
inline Vec2 screenBottomCenter(const GameSnapshot& s) { return Vec2(s.windowW * 0.5f, s.windowH - 1.f); }

// ---------------------------------------------------------------- movement
// Drive W/A/S/D toward a desired world heading (yaw degrees); releases all four when idle.
void driveKeys(Game& g, const GameSnapshot& s, float desiredYaw);
void releaseDriveKeys(Game& g);

// ---------------------------------------------------------------- misc
Rng& rng();
// Simple key edge detection for behaviors polling client().keyDown.
struct KeyEdge {
  bool prev = false;
  // gameplayPaused, not menuOpen: in External mode the menu is always open
  bool pressed(int key) { bool now = client().keyDown(key) && !client().gameplayPaused(); bool hit = now && !prev; prev = now; return hit; }
  bool held(int key) { prev = client().keyDown(key) && !client().gameplayPaused(); return prev; }
};

// Distance from our eye to an entity's box (0 when we can't see the box center).
inline float distTo(const GameSnapshot& s, const EntityInfo& e) { return s.self.eye.distTo(effPos(s, e)); }

// Block registry names commonly referenced (block-esp, bed plates, tools).
extern const std::vector<std::string> kBedBlocks;

} // namespace grinch::bh
