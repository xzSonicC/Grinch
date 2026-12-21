// Ported the reference client behaviors: the anchor / crystal / cart combat families plus
// cobweb-placer, anti-web and ghost-place (21 modules).
// Mechanics follow the deobfuscated Java: randomized delay ranges per action,
// hotbar swap + swap-back around each step, damage-gated detonation.
#include "modules/port_helpers.h"
#include <cmath>
#include <map>
#include <set>

namespace grinch::bh::pfx {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

// Anchor blocks we placed (feet-cell coords), for "Only Own Anchors".
inline std::set<uint64_t>& ownAnchors() { static std::set<uint64_t> s; return s; }
inline uint64_t cellKey(const Vec3& c) {
  return ((uint64_t)(uint32_t)c.x << 40) ^ ((uint64_t)(uint32_t)c.y << 20) ^ (uint64_t)(uint32_t)c.z;
}
inline void markOwnAnchor(const Vec3& c) { ownAnchors().insert(cellKey(c)); }
inline bool isOwnAnchor(const Vec3& c) { return ownAnchors().count(cellKey(c)) > 0; }
// An anchor we just detonated still reads as an anchor until the server's answer
// arrives (a ping in internal, longer in the agent modes): clicking it again with
// glowstone would drop a stray block into the empty cell.
inline std::map<uint64_t, uint64_t>& explodedAt() { static std::map<uint64_t, uint64_t> m; return m; }
inline void markExploded(const Vec3& c) {
  auto& m = explodedAt();
  if (m.size() > 64) m.clear();
  m[cellKey(c)] = nowMs();
}
inline bool recentlyExploded(const Vec3& c) {
  auto& m = explodedAt();
  auto it = m.find(cellKey(c));
  return it != m.end() && nowMs() - it->second < 800;
}
inline bool anchorAt(Game& g, const Vec3& c) {
  if (recentlyExploded(c)) return false;
  return isId(g.blockNameAt(Vec3(c.x + .5f, c.y + .5f, c.z + .5f)), "respawn_anchor");
}
// 1 = respawn anchor, 0 = something else, -1 = not known yet (agent modes: the
// game has not answered for a cell we just changed). Callers retry on -1.
inline int anchorState(Game& g, const Vec3& c) {
  if (recentlyExploded(c)) return 0;
  int i = g.blockIndexAt(Vec3(c.x + .5f, c.y + .5f, c.z + .5f), {"respawn_anchor", "minecraft:respawn_anchor"});
  return i >= 0 ? 1 : (i == -2 ? -1 : 0);
}
// Anchors YOU place by hand count as own too ("Only Own" used to mean only the
// ones our modules placed, so hand-placed anchors were never covered/exploded).
// A right click holding an anchor snapshots the anchors around; any new one in
// the next 1.5 s is yours. Every anchor module with an Only Own setting calls this.
inline void trackManualAnchors(Game& g, const GameSnapshot& s) {
  static uint64_t clickAt = 0;
  static bool wasDown = false;
  static std::set<uint64_t> before;
  bool down = client().mouseDown(1) && holdingLike(s.self, "respawn_anchor");
  auto scan = [&](auto fn) {
    Vec3 base = blockCoord(s.self.pos);
    for (int dy = -2; dy <= 2; dy++)
      for (int dx = -5; dx <= 5; dx++)
        for (int dz = -5; dz <= 5; dz++) {
          Vec3 c(base.x + dx, base.y + dy, base.z + dz);
          if (anchorState(g, c) == 1) fn(c);
        }
  };
  if (down && !wasDown) { // fresh right click with an anchor in hand
    before.clear();
    scan([&](const Vec3& c) { before.insert(cellKey(c)); });
    clickAt = nowMs();
  }
  wasDown = down;
  if (clickAt && nowMs() - clickAt < 1500)
    scan([&](const Vec3& c) { if (!before.count(cellKey(c))) markOwnAnchor(c); });
}
inline bool obbyAt(Game& g, const Vec3& c) {
  std::string n = g.blockNameAt(Vec3(c.x + .5f, c.y + .5f, c.z + .5f));
  return isId(n, "obsidian") || isId(n, "bedrock");
}
inline bool airAt(Game& g, const Vec3& c) {
  return g.blockNameAt(Vec3(c.x + .5f, c.y + .5f, c.z + .5f)).empty();
}
inline std::string itemAt(Game& g, const Vec3& c) {
  return g.blockNameAt(Vec3(c.x + .5f, c.y + .5f, c.z + .5f));
}
// A full block cannot go where a player stands: the server refuses it and the
// cell stays empty, so a module would try the same spot forever.
inline bool cellHasPlayer(const GameSnapshot& s, const Vec3& c) {
  auto overlaps = [&](const Vec3& feet, float width, float height) {
    float hw = width * 0.5f;
    return feet.x + hw > c.x && feet.x - hw < c.x + 1.f && feet.z + hw > c.z && feet.z - hw < c.z + 1.f &&
           feet.y + height > c.y && feet.y < c.y + 1.f;
  };
  if (overlaps(s.self.pos, 0.6f, 1.8f)) return true;
  for (auto& e : s.entities)
    if (e.kind == EntKind::Player && !e.dead && overlaps(e.pos, e.size.x, e.size.y)) return true;
  return false;
}
// A cover block must not be placed against the anchor it covers: a glowstone click
// on an anchor charges it instead of placing anything.
inline bool coverPlaceable(Game& g, const Vec3& cell, const Vec3& anchor) {
  PlaceTarget t;
  return placeVia(g, cell, t) && !(t.block.x == anchor.x && t.block.y == anchor.y && t.block.z == anchor.z);
}
// the free cell in front of the first block the look ray hits (where a place lands)
inline bool lookPlaceCell(Game& g, const GameSnapshot& s, Vec3& out) {
  Vec3 dir = mcLookDir(s.self.yaw, s.self.pitch);
  Vec3 prev = blockCoord(s.self.eye);
  for (float t = 0.05f; t <= 4.5f; t += 0.05f) {
    Vec3 c = blockCoord(s.self.eye + dir * t);
    if (c.x == prev.x && c.y == prev.y && c.z == prev.z) continue;
    if (solidAt(g, c)) { out = prev; return airAt(g, prev); }
    prev = c;
  }
  return false;
}
// Right-click a block cell center on its top face (anchor charge / detonate / cart steps).
inline void useOnTop(Game& g, const Vec3& c) { g.useItemOn(Vec3(c.x + .5f, c.y + 1.f, c.z + .5f), c, 1); }

// Swap helper: switch to a hotbar item through the shared inventory manager, so
// modules take turns on the hotbar instead of fighting over it (the reference's
// InvManager discipline: one real switch per window, original slot restored by
// release/housekeep). prevSlot mirrors the player's real pre-swap slot for
// callers that read it as a "currently swapped" flag.
struct Swapper {
  int prevSlot = -1;
  bool swapTo(Game& g, const PlayerInfo& p, const char* frag, uint64_t revertMs = 600) {
    int idx = hotbarFind(p, frag);
    if (idx < 0) return false;
    prevSlot = invq::originalSlot() >= 0 ? invq::originalSlot() : p.hotbarIndex;
    return invq::hold(g, p, idx, revertMs, this);
  }
  void back(Game& g, const PlayerInfo& p) {
    if (prevSlot < 0) return;
    invq::release(g, p);
    prevSlot = -1;
  }
  // swap-back off: stay on the item (no auto-revert later)
  void keep() {
    if (prevSlot < 0) return;
    invq::keep();
    prevSlot = -1;
  }
  void finish(Game& g, const PlayerInfo& p, bool swapBack) { swapBack ? back(g, p) : keep(); }
};

// The 26 cells around a position, feet level first (the reference's candidate ring).
inline std::vector<Vec3> ringCells(const Vec3& feet, int r) {
  std::vector<Vec3> out;
  Vec3 base = blockCoord(feet);
  for (int dy = 0; dy <= 1; dy++)
    for (int dx = -r; dx <= r; dx++)
      for (int dz = -r; dz <= r; dz++) {
        if (std::abs(dx) + std::abs(dz) > r + (r > 1 ? 1 : 0)) continue;
        out.push_back(Vec3(base.x + dx, base.y + dy, base.z + dz));
      }
  return out;
}

// ============================================================ Anchor Placer
namespace {
struct AnchorPlacerB : Behavior {
  Timer delay_;
  bool placed_ = false;
  void onEnable(Module&) override { delay_.reset(); placed_ = false; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (!delay_.elapsed(rangeMs(m, "anchor-placer-delay"))) return;
    Vec3 cell;
    if (!lookPlaceCell(g, s, cell)) return; // where your crosshair lands (reference: the crosshair block)
    Swapper sw;
    if (m.enumVal("anchor-placer-swap") == "Swap") {
      if (!sw.swapTo(g, s.self, "respawn_anchor")) return;
    } else if (!holdingLike(s.self, "respawn_anchor")) return;
    bool silent = m.bval("anchor-placer-silent-aim");
    if (silent) { // face the spot for the place, camera put back right after
      Vec3 c = Vec3(cell.x + .5f, cell.y + .5f, cell.z + .5f);
      float yaw, pitch; anglesTo(s.self.eye, c, yaw, pitch);
      if (!silentFovOk(s, yaw, m.fval("anchor-placer-silent-aim-fov"))) { // outside the Silent Aim FOV
        sw.finish(g, s.self, m.bval("anchor-placer-swap-back"));
        return;
      }
      aimAction(yaw, pitch);
    }
    bool placedNow = placeAt(g, cell);
    if (silent) silentRestore(s);
    if (placedNow) {
      markOwnAnchor(cell);
      placed_ = true;
      delay_.reset();
      sw.finish(g, s.self, m.bval("anchor-placer-swap-back"));
      if (m.enumVal("anchor-placer-fire-mode") == "One-Shot" && placed_) m.setEnabled(false);
    } else sw.finish(g, s.self, m.bval("anchor-placer-swap-back"));
  }
};
REGISTER_BEHAVIOR(AnchorPlacerB, "anchor-placer");
} // namespace

// ============================================================ Anchor Exploder
namespace {
struct AnchorExploderB : Behavior {
  // click the anchor's top face; silent = aimed at it for the click only
  bool silentUse(Game& g, const GameSnapshot& s, const Module& m, bool silent) {
    if (!silent) { useOnTop(g, anchor_); return true; }
    float yaw, pitch;
    anglesTo(s.self.eye, Vec3(anchor_.x + .5f, anchor_.y + 1.f, anchor_.z + .5f), yaw, pitch);
    if (!silentFovOk(s, yaw, m.fval("anchor-exploder-silent-aim-fov"))) return false;
    aimAction(yaw, pitch);
    useOnTop(g, anchor_);
    silentRestore(s);
    return true;
  }
  Timer step_;
  enum Phase { Idle, Charge, Boom } phase_ = Idle;
  Vec3 anchor_;
  void onEnable(Module&) override { phase_ = Idle; step_.reset(); }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (s.inGame) trackManualAnchors(g, s);
    if (!s.inGame || client().gameplayPaused()) return;
    if (!step_.elapsed(rangeMs(m, "anchor-exploder-delay"))) return;
    if (phase_ == Idle) {
      // find the nearest anchor cell within 6 blocks of us or of an enemy
      Vec3 base = blockCoord(s.self.pos);
      const EntityInfo* t = playerTarget(s, 8.f);
      if (t) base = blockCoord(t->pos);
      for (auto& c : ringCells(base, 3)) {
        if (!anchorAt(g, c)) continue;
        if (m.bval("anchor-exploder-only-own-anchors") && !isOwnAnchor(c)) continue;
        anchor_ = c; phase_ = Charge; step_.reset();
        if (grinchDebugOn()) dlogf("exploder: found anchor %.0f %.0f %.0f", c.x, c.y, c.z);
        return;
      }
      return;
    }
    if (phase_ == Charge) {
      { int as = anchorState(g, anchor_); if (as < 0) return; /* not answered yet: retry */ if (!as) { phase_ = Idle; return; } }
      if (m.bval("anchor-exploder-glowstone")) {
        Swapper sw;
        if (m.enumVal("anchor-exploder-glowstone-swap") == "Swap") {
          if (!sw.swapTo(g, s.self, "glowstone")) {
            if (grinchDebugOn()) dlogf("exploder: glowstone swap failed (hotbar slot %d, held '%s')", hotbarFind(s.self, "glowstone"), s.self.heldName.c_str());
            return;
          }
        }
        if (!silentUse(g, s, m, m.bval("anchor-exploder-silent-aim-glowstone"))) { // outside the Silent Aim FOV
          sw.finish(g, s.self, m.bval("anchor-exploder-glowstone-swap-back"));
          return;
        }
        sw.finish(g, s.self, m.bval("anchor-exploder-glowstone-swap-back"));
      }
      phase_ = Boom; step_.reset();
      return;
    }
    // Boom
    { int as = anchorState(g, anchor_); if (as < 0) return; /* not answered yet: retry */ if (!as) { phase_ = Idle; return; } }
    if (m.bval("anchor-exploder-explode-damage-tick")) {
      const EntityInfo* t = playerTarget(s, 6.f);
      if (t && t->hurtTime > 0) return; // enemy still invulnerable, hold fire
    }
    if (!m.bval("anchor-exploder-explode")) { phase_ = Idle; return; }
    {
      Swapper sw;
      int slot = (int)m.fval("anchor-exploder-explode-slot") - 1;
      if (m.enumVal("anchor-exploder-explode-swap") == "Swap" && slot >= 0 && slot < 9 && slot != s.self.hotbarIndex) {
        sw.prevSlot = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
        if (!invq::hold(g, s.self, slot)) return; // switch pending: retry next tick
      }
      if (!silentUse(g, s, m, m.bval("anchor-exploder-silent-aim-explode"))) return; // outside the Silent Aim FOV
      markExploded(anchor_);
      sw.finish(g, s.self, m.bval("anchor-exploder-explode-swap-back"));
    }
    phase_ = Idle; step_.reset();
    if (m.bval("anchor-exploder-disable-after-explode")) m.setEnabled(false);
  }
};
REGISTER_BEHAVIOR(AnchorExploderB, "anchor-exploder");
} // namespace

// ============================================================ Anchor Macro
namespace {
struct AnchorMacroB : Behavior {
  KeyEdge place_;
  Timer step_;
  enum Phase { Idle, Place, Charge, Boom } phase_ = Idle;
  Vec3 anchor_;
  int prevSlot_ = -1;
  void onEnable(Module&) override { phase_ = Idle; step_.reset(); }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    int bind = m.kval("anchor-macro-place-bind");
    bool wantPlace = m.bval("anchor-macro-place") &&
                    (bind == 0 ? true : place_.pressed(bind));
    if (phase_ == Idle) {
      if (!wantPlace) return;
      Vec3 cell;
      if (!lookPlaceCell(g, s, cell)) return;
      anchor_ = cell;
      phase_ = Place; step_.reset();
    }
    if (!step_.elapsed(rangeMs(m, "anchor-macro-delay"))) return;
    if (phase_ == Place) {
      Swapper sw;
      if (m.enumVal("anchor-macro-place-swap") == "Swap") {
        if (hotbarFind(s.self, "respawn_anchor") < 0) { phase_ = Idle; return; }
        if (!sw.swapTo(g, s.self, "respawn_anchor")) return; // switch pending: retry
      } else if (!holdingLike(s.self, "respawn_anchor")) { phase_ = Idle; return; }
      if (placeAt(g, anchor_)) {
        markOwnAnchor(anchor_);
        sw.finish(g, s.self, m.bval("anchor-macro-place-swap-back"));
        phase_ = Charge; step_.reset();
      } else phase_ = Idle;
      return;
    }
    if (phase_ == Charge) {
      { int as = anchorState(g, anchor_); if (as < 0) return; /* not answered yet: retry */ if (!as) { phase_ = Idle; return; } }
      if (m.bval("anchor-macro-glowstone")) {
        Swapper sw;
        if (m.enumVal("anchor-macro-glowstone-swap") == "Swap") {
          if (hotbarFind(s.self, "glowstone") < 0) { phase_ = Idle; return; }
          if (!sw.swapTo(g, s.self, "glowstone")) return; // switch pending: retry
        }
        useOnTop(g, anchor_);
        sw.finish(g, s.self, m.bval("anchor-macro-glowstone-swap-back"));
      }
      phase_ = Boom; step_.reset();
      return;
    }
    { int as = anchorState(g, anchor_); if (as < 0) return; /* not answered yet: retry */ if (!as) { phase_ = Idle; return; } }
    if (m.bval("anchor-macro-explode")) {
      Swapper sw;
      int slot = (int)m.fval("anchor-macro-explode-slot") - 1;
      if (m.enumVal("anchor-macro-explode-swap") == "Swap" && slot >= 0 && slot < 9 && slot != s.self.hotbarIndex) {
        sw.prevSlot = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
        if (!invq::hold(g, s.self, slot)) return; // switch pending: retry next tick
      }
      useOnTop(g, anchor_);
      markExploded(anchor_);
      sw.finish(g, s.self, m.bval("anchor-macro-explode-swap-back"));
    }
    phase_ = Idle; step_.reset();
  }
};
REGISTER_BEHAVIOR(AnchorMacroB, "anchor-macro");
} // namespace

// ============================================================ Auto Anchor
namespace {
struct AutoAnchorB : Behavior {
  enum Phase { Idle, Place, Cover, Charge, Boom } phase_ = Idle;
  Timer step_; uint64_t target_ = 0, retryAt_ = 0;
  Vec3 anchor_, cover_;
  void onEnable(Module&) override { phase_ = Idle; step_.reset(); }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    const EntityInfo* t = byHandle(s, target_);
    if (!t || !isEnemyOf(s, *t, false) || distTo(s, *t) > 8.f ||
        !playerTarget(s, 16.f)) {
      const EntityInfo* nt = playerTarget(s, m.fval("auto-anchor-target-range"));
      if (!nt) { if (phase_ == Idle) return; phase_ = Idle; return; }
      target_ = nt->handle; t = nt; phase_ = Idle;
    }
    switch (phase_) {
    case Idle: {
      if (nowMs() < retryAt_) return;
      if (!step_.elapsed(rangeMs(m, "auto-anchor-place-delay"))) return;
      if (m.bval("auto-anchor-only-existing")) { // reuse an anchor already at their feet
        for (auto& c : ringCells(t->pos, 1))
          if (anchorAt(g, c)) { anchor_ = c; phase_ = Charge; step_.reset(); return; }
        return;
      }
      // pick the adjacent cell with the best damage / self-damage trade
      Vec3 best{}; float bestDmg = -1.f;
      for (auto& c : ringCells(t->pos, 1)) {
        PlaceTarget tmp;
        if (!airAt(g, c) || cellHasPlayer(s, c) || !placeVia(g, c, tmp)) continue;
        Vec3 ctr(c.x + .5f, c.y + .5f, c.z + .5f);
        float dmg = blastDamage(g, s, ctr, kPowerAnchor, blastTarget(*t));
        float self = blastDamage(g, s, ctr, kPowerAnchor, blastSelf(s));
        if (dmg < m.fval("auto-anchor-min-damage")) continue;
        if (self > m.fval("auto-anchor-max-self-damage")) continue;
        if (m.bval("auto-anchor-anti-suicide") && self >= s.self.health + s.self.absorption) continue;
        if (dmg - self > bestDmg) { bestDmg = dmg - self; best = c; }
      }
      if (bestDmg < 0.f) return;
      anchor_ = best;
      if (m.bval("auto-anchor-safe-anchor")) { // cover between anchor and us
        Vec3 selfC = blockCoord(s.self.pos);
        Vec3 d = Vec3(selfC.x - anchor_.x, 0, selfC.z - anchor_.z);
        if (d.length() > 0.01f) d = d.normalized();
        cover_ = Vec3(anchor_.x + (int)std::round(d.x), anchor_.y, anchor_.z + (int)std::round(d.z));
        if (!airAt(g, cover_) || cellHasPlayer(s, cover_)) cover_ = Vec3(anchor_.x, anchor_.y + 1, anchor_.z);
      }
      phase_ = Place; step_.reset();
      return;
    }
    case Place: {
      if (!step_.elapsed(rangeMs(m, "auto-anchor-place-delay"))) return;
      if (!airAt(g, anchor_)) { phase_ = Charge; return; } // someone filled it, keep going
      Swapper sw;
      if (hotbarFind(s.self, "respawn_anchor") < 0 && !holdingLike(s.self, "respawn_anchor")) { phase_ = Idle; return; }
      if (!sw.swapTo(g, s.self, "respawn_anchor") && !holdingLike(s.self, "respawn_anchor")) return; // switch pending: retry
      if (m.bval("auto-anchor-rotate-silently")) {
        Vec3 c = Vec3(anchor_.x + .5f, anchor_.y + 1.f, anchor_.z + .5f);
        float yaw, pitch; anglesTo(s.self.eye, c, yaw, pitch);
        rot::snap(yaw, pitch);
      }
      if (placeAt(g, anchor_)) {
        markOwnAnchor(anchor_);
        sw.finish(g, s.self, m.bval("auto-anchor-swap-back"));
        phase_ = m.bval("auto-anchor-safe-anchor") && airAt(g, cover_) ? Cover : Charge;
        step_.reset();
      } else sw.finish(g, s.self, m.bval("auto-anchor-swap-back"));
      return;
    }
    case Cover: {
      if (!step_.elapsed(rangeMs(m, "auto-anchor-place-delay"))) return;
      const char* blk = m.enumVal("auto-anchor-safe-block") == "Obsidian" ? "obsidian" : "glowstone";
      Swapper sw;
      if (hotbarFind(s.self, blk) < 0 && !holdingLike(s.self, blk)) { phase_ = Charge; return; }
      if (!coverPlaceable(g, cover_, anchor_)) { phase_ = Charge; return; }
      if (!sw.swapTo(g, s.self, blk) && !holdingLike(s.self, blk)) return; // switch pending: retry
      if (placeAt(g, cover_)) markOwnAnchor(cover_);
      sw.finish(g, s.self, m.bval("auto-anchor-swap-back"));
      phase_ = Charge; step_.reset();
      return;
    }
    case Charge: {
      if (!step_.elapsed(rangeMs(m, "auto-anchor-charge-delay"))) return;
      { int as = anchorState(g, anchor_); if (as < 0) return; /* not answered yet: retry */ if (!as) { retryAt_ = nowMs() + 400; phase_ = Idle; return; } } // the place did not land: not again right away
      Swapper sw;
      if (hotbarFind(s.self, "glowstone") < 0 && !holdingLike(s.self, "glowstone")) { phase_ = Idle; return; }
      if (!sw.swapTo(g, s.self, "glowstone") && !holdingLike(s.self, "glowstone")) return; // switch pending: retry
      if (m.bval("auto-anchor-rotate-silently")) {
        Vec3 c = Vec3(anchor_.x + .5f, anchor_.y + 1.f, anchor_.z + .5f);
        float yaw, pitch; anglesTo(s.self.eye, c, yaw, pitch);
        rot::snap(yaw, pitch);
      }
      useOnTop(g, anchor_);
      sw.finish(g, s.self, m.bval("auto-anchor-swap-back"));
      phase_ = Boom; step_.reset();
      return;
    }
    case Boom: {
      if (!step_.elapsed(rangeMs(m, "auto-anchor-detonate-delay"))) return;
      { int as = anchorState(g, anchor_); if (as < 0) return; /* not answered yet: retry */ if (!as) { phase_ = Idle; return; } }
      float self = blastDamage(g, s, Vec3(anchor_.x + .5f, anchor_.y + .5f, anchor_.z + .5f), kPowerAnchor,
                                  blastSelf(s));
      if (m.bval("auto-anchor-anti-suicide") && self >= s.self.health + s.self.absorption) return;
      if (t->hurtTime > 0) return; // damage tick
      useOnTop(g, anchor_);
      markExploded(anchor_);
      phase_ = Idle; step_.reset();
      return;
    }
    }
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("auto-anchor-render")) return;
    if (phase_ == Idle) return;
    Vec2 a;
    if (w2s(s, Vec3(anchor_.x + .5f, anchor_.y + .5f, anchor_.z + .5f), a))
      dl.rectOutline(Vec2(a.x - 10, a.y - 10), Vec2(a.x + 10, a.y + 10), m.cval("auto-anchor-anchor-color"), 1.5f, 3.f);
    if (phase_ >= Cover) {
      Vec2 c;
      if (w2s(s, Vec3(cover_.x + .5f, cover_.y + .5f, cover_.z + .5f), c))
        dl.rectOutline(Vec2(c.x - 8, c.y - 8), Vec2(c.x + 8, c.y + 8), m.cval("auto-anchor-safe-color"), 1.f, 2.f);
    }
    if (const EntityInfo* t = byHandle(s, target_)) {
      Box3 b = entBox(*t, 0.1f);
      drawBox3D(dl, s, b, m.cval("auto-anchor-target-color"), 1.5f);
    }
  }
};
REGISTER_BEHAVIOR(AutoAnchorB, "auto-anchor");
} // namespace

// ============================================================ Double Anchor
namespace {
struct DoubleAnchorB : Behavior {
  Timer step_;
  KeyEdge bind_;
  Vec3 cell_;
  bool primed_ = false;
  // macro: place -> charge -> explode at the crosshair, Macro Delay between steps
  enum MStage { MIdle, MPlace, MCharge, MExplode } mstage_ = MIdle;
  Vec3 mcell_;
  Timer mstep_, mwait_;
  uint64_t mdelay_ = 0;
  Swapper msw_;

  void mnext(Module& m, MStage st) { mstage_ = st; mstep_.reset(); mdelay_ = rangeMs(m, "double-anchor-macro-delay"); }
  void mend(Game& g, const GameSnapshot& s, Module& m) {
    if (m.bval("double-anchor-macro-swap-back")) msw_.back(g, s.self); else msw_.keep();
    mstage_ = MIdle;
  }
  bool swapFor(Module& m, Game& g, const GameSnapshot& s, const char* item) {
    if (holdingLike(s.self, item)) return true;
    if (m.enumVal("double-anchor-macro-swap") != "Swap") return false; // None: hold it yourself
    if (msw_.prevSlot < 0) return msw_.swapTo(g, s.self, item, 3600000);
    int slot = hotbarFind(s.self, item);
    return slot >= 0 && invq::hold(g, s.self, slot, 3600000, &msw_);
  }

  void tickMacro(Module& m, Game& g, const GameSnapshot& s) {
    int b = m.kval("double-anchor-macro-bind");
    bool pressed = b && bind_.pressed(b);
    bool held = b && client().keyDown(b);
    if (mstage_ == MIdle) {
      if (!pressed && !(held && m.bval("double-anchor-macro-hold-repeat"))) return;
      if (!lookPlaceCell(g, s, mcell_)) return;
      mnext(m, MPlace);
      return;
    }
    if (!mstep_.elapsed(mdelay_)) return;
    switch (mstage_) {
    case MPlace:
      if (!swapFor(m, g, s, "respawn_anchor")) { if (hotbarFind(s.self, "respawn_anchor") < 0) mend(g, s, m); return; }
      if (!placeAt(g, mcell_)) { mend(g, s, m); return; }
      markOwnAnchor(mcell_);
      mnext(m, MCharge);
      return;
    case MCharge: {
      int as = anchorState(g, mcell_);
      if (as < 0) return;                 // not answered yet (agent modes): retry
      if (!as) { mend(g, s, m); return; }  // the place did not land
      if (!swapFor(m, g, s, "glowstone")) { if (hotbarFind(s.self, "glowstone") < 0) mend(g, s, m); return; }
      useOnTop(g, mcell_);
      mnext(m, MExplode);
      mwait_.reset();
      return;
    }
    case MExplode: {
      int as = anchorState(g, mcell_);
      if (as < 0) return;
      if (!as) { mend(g, s, m); return; }
      // Damage Tick: wait (up to Max Wait) for the target's hurt time to clear
      if (m.bval("double-anchor-macro-damage-tick")) {
        const EntityInfo* t = playerTarget(s, m.fval("double-anchor-macro-damage-tick-range"));
        if (t && t->hurtTime > 0 && !mwait_.elapsed((uint64_t)m.fval("double-anchor-macro-damage-tick-max-wait"))) return;
      }
      // explode with the Explode Slot item (a totem there keeps you alive); never glowstone
      int slot = (int)m.fval("double-anchor-macro-explode-slot") - 1;
      if (m.enumVal("double-anchor-macro-swap") == "Swap" && slot >= 0 && slot < 9 && slot != s.self.hotbarIndex) {
        if (msw_.prevSlot < 0) msw_.prevSlot = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
        if (!invq::hold(g, s.self, slot, 3600000, &msw_)) return;
      } else if (holdingLike(s.self, "glowstone")) return; // would only add a charge
      useOnTop(g, mcell_);
      markExploded(mcell_);
      mend(g, s, m);
      return;
    }
    default: return;
    }
  }

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    trackManualAnchors(g, s);
    tickMacro(m, g, s);
    if (mstage_ != MIdle) return; // the macro owns the hotbar right now
    if (glowPending_) { // Glow Stone: charge the second anchor once it is really there
      if (!step_.elapsed(rangeMs(m, "double-anchor-delay"))) return;
      int as = anchorState(g, glowCell_);
      if (as < 0) return;
      glowPending_ = false;
      if (as == 1) {
        Swapper gs;
        if (gs.swapTo(g, s.self, "glowstone") || holdingLike(s.self, "glowstone")) useOnTop(g, glowCell_);
      }
      return;
    }
    const EntityInfo* t = playerTarget(s, 5.f);
    if (!t) { primed_ = false; return; }
    if (!primed_) {
      // "anchoring" = an anchor of ours right next to their feet (an anchor is a
      // full block: nobody stands INSIDE one)
      const Vec3* first = nullptr;
      auto cells = ringCells(t->pos, 1);
      for (auto& c : cells) if (anchorState(g, c) == 1 && isOwnAnchor(c)) { first = &c; break; }
      if (!first) return;
      if (rng().next01() * 100.f > m.fval("double-anchor-chance")) return;
      primed_ = true; step_.reset();
      cell_ = Vec3(first->x, first->y + 1, first->z); // in the air above the first anchor
      return;
    }
    if (!step_.elapsed(rangeMs(m, "double-anchor-delay"))) return;
    if (!airAt(g, cell_) || cellHasPlayer(s, cell_)) { primed_ = false; return; }
    Swapper sw;
    if (!sw.swapTo(g, s.self, "respawn_anchor") && !holdingLike(s.self, "respawn_anchor")) return;
    if (placeAt(g, cell_)) {
      markOwnAnchor(cell_);
      primed_ = false;
      if (m.bval("double-anchor-glow-stone")) { glowPending_ = true; glowCell_ = cell_; step_.reset(); }
    }
  }
  bool glowPending_ = false;
  Vec3 glowCell_;
};
REGISTER_BEHAVIOR(DoubleAnchorB, "double-anchor");
} // namespace

// ============================================================ Safe Anchor
namespace {
struct SafeAnchorB : Behavior {
  Timer step_;
  struct Covered { Vec3 cell; int placed = 0; };
  std::map<uint64_t, Covered> covered_; // per anchor: how many cover blocks it got
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    trackManualAnchors(g, s);
    if (!step_.elapsed(rangeMs(m, "safe-anchor-delay"))) return;
    for (auto it = covered_.begin(); it != covered_.end();)
      it = anchorState(g, it->second.cell) == 0 ? covered_.erase(it) : std::next(it);
    int limit = (int)m.fval("safe-anchor-limit");
    bool blatant = m.enumVal("safe-anchor-mode") == "Blatant";
    bool afterCharge = m.enumVal("safe-anchor-when") == "After Charge";
    // find an anchor that would hurt us
    Vec3 best{}; float bestDmg = 0.f;
    for (auto& c : ringCells(blatant ? s.self.pos : s.self.eye, 4)) {
      if (!anchorAt(g, c)) continue;
      if (m.bval("safe-anchor-only-own") && !isOwnAnchor(c)) continue;
      auto done = covered_.find(cellKey(c));
      if (done != covered_.end() && done->second.placed >= limit) continue;
      // When: Before Charge covers as soon as it stands; After Charge waits for glowstone
      if (afterCharge && g.anchorChargeAt(Vec3(c.x + .5f, c.y + .5f, c.z + .5f)) < 1) continue;
      float dmg = blastDamage(g, s, Vec3(c.x + .5f, c.y + .5f, c.z + .5f), kPowerAnchor, blastSelf(s));
      if (dmg >= m.fval("safe-anchor-min-damage") && dmg > bestDmg) { bestDmg = dmg; best = c; }
    }
    if (bestDmg <= 0.f) return;
    if (bestDmg <= m.fval("safe-anchor-max-damage")) return; // already soaked enough
    // place a cover block toward ourselves
    Vec3 selfC = blockCoord(s.self.pos);
    Vec3 d = Vec3(selfC.x - best.x, 0, selfC.z - best.z);
    if (d.length() > 0.01f) d = d.normalized();
    Vec3 coverCell(best.x + (int)std::round(d.x), best.y, best.z + (int)std::round(d.z));
    if (!airAt(g, coverCell) || cellHasPlayer(s, coverCell)) coverCell = Vec3(best.x, best.y + 1, best.z);
    if (!airAt(g, coverCell) || cellHasPlayer(s, coverCell) || !coverPlaceable(g, coverCell, best)) return;
    const char* blk = m.enumVal("safe-anchor-block") == "Obsidian" ? "obsidian" : "glowstone";
    Swapper sw;
    if (!sw.swapTo(g, s.self, blk) && !holdingLike(s.self, blk)) return;
    if (placeAt(g, coverCell)) {
      Covered& cv = covered_[cellKey(best)];
      cv.cell = best;
      cv.placed++;
      step_.reset();
      if (m.bval("safe-anchor-swap-back") || m.enumVal("safe-anchor-swap") != "None") sw.back(g, s.self);
    }
  }
};
REGISTER_BEHAVIOR(SafeAnchorB, "safe-anchor");
} // namespace

// ============================================================ Anchor Pearl Catch
namespace {
struct AnchorPearlCatchB : Behavior {
  enum Phase { Idle, Place, Cover, Charge, Boom } phase_ = Idle;
  Timer step_, boom_; uint64_t pearl_ = 0; Vec3 landing_, anchor_, cover_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (phase_ == Idle) {
      const EntityInfo* p = byHandle(s, pearl_);
      if (!p || p->dead) {
        p = nullptr;
        for (auto& e : s.entities) {
          if (e.dead || e.kind != EntKind::Projectile || !contains(lower(e.typeName), "pearl")) continue;
          if (distTo(s, e) > m.fval("anchor-pearl-catch-scan-range")) continue;
          pearl_ = e.handle; p = &e; break;
        }
      }
      if (!p) return;
      // simulate the pearl's arc with its per-tick velocity
      Vec3 v = p->pos - p->prevPos;
      bool hit = false;
      landing_ = simulateLanding(p->pos, v, 0.03f, 0.f, 120, &hit);
      if (!hit) return;
      if (s.self.pos.distTo(landing_) > m.fval("anchor-pearl-catch-scan-range")) return;
      anchor_ = blockCoord(landing_);
      if (!airAt(g, anchor_)) return;
      float dmg = blastDamage(g, s, Vec3(anchor_.x + .5f, anchor_.y + .5f, anchor_.z + .5f), kPowerAnchor, blastPoint(landing_));
      if (dmg < m.fval("anchor-pearl-catch-min-damage")) return;
      float self = blastDamage(g, s, Vec3(anchor_.x + .5f, anchor_.y + .5f, anchor_.z + .5f), kPowerAnchor, blastSelf(s));
      if (self > m.fval("anchor-pearl-catch-max-self-damage")) return;
      if (m.bval("anchor-pearl-catch-anti-suicide") && self >= s.self.health) return;
      Vec3 selfC = blockCoord(s.self.pos);
      Vec3 d = Vec3(selfC.x - anchor_.x, 0, selfC.z - anchor_.z);
      if (d.length() > 0.01f) d = d.normalized();
      cover_ = Vec3(anchor_.x + (int)std::round(d.x), anchor_.y, anchor_.z + (int)std::round(d.z));
      phase_ = Place; step_.reset();
      return;
    }
    switch (phase_) {
    case Place: {
      if (!step_.elapsed(rangeMs(m, "anchor-pearl-catch-place-delay"))) return;
      Swapper sw;
      if (hotbarFind(s.self, "respawn_anchor") < 0 && !holdingLike(s.self, "respawn_anchor")) { phase_ = Idle; return; }
      if (!sw.swapTo(g, s.self, "respawn_anchor") && !holdingLike(s.self, "respawn_anchor")) return; // switch pending: retry
      bool silent = m.bval("anchor-pearl-catch-rotate-silently");
      if (silent) { // aimed for the click only; the camera is put back right after
        float yaw, pitch; anglesTo(s.self.eye, Vec3(anchor_.x + .5f, anchor_.y + 1.f, anchor_.z + .5f), yaw, pitch);
        if (!silentFovOk(s, yaw, m.fval("anchor-pearl-catch-silent-aim-fov"))) return; // outside the Silent Aim FOV: retry next tick
        aimAction(yaw, pitch);
      }
      bool placedNow = placeAt(g, anchor_);
      if (silent) silentRestore(s);
      if (placedNow) {
        markOwnAnchor(anchor_);
        sw.finish(g, s.self, m.bval("anchor-pearl-catch-swap-back"));
        phase_ = m.bval("anchor-pearl-catch-safe-anchor") && airAt(g, cover_) ? Cover : Charge;
        step_.reset();
      } else phase_ = Idle;
      return;
    }
    case Cover: {
      if (!step_.elapsed(rangeMs(m, "anchor-pearl-catch-place-delay"))) return;
      const char* blk = m.enumVal("anchor-pearl-catch-safe-block") == "Obsidian" ? "obsidian" : "glowstone";
      Swapper sw;
      if (hotbarFind(s.self, blk) < 0 && !holdingLike(s.self, blk)) { phase_ = Charge; return; }
      if (!coverPlaceable(g, cover_, anchor_)) { phase_ = Charge; return; }
      if (!sw.swapTo(g, s.self, blk) && !holdingLike(s.self, blk)) return; // switch pending: retry
      if (placeAt(g, cover_)) markOwnAnchor(cover_);
      sw.finish(g, s.self, m.bval("anchor-pearl-catch-swap-back"));
      phase_ = Charge; step_.reset();
      return;
    }
    case Charge: {
      if (!step_.elapsed(rangeMs(m, "anchor-pearl-catch-charge-delay"))) return;
      { int as = anchorState(g, anchor_); if (as < 0) return; /* not answered yet: retry */ if (!as) { phase_ = Idle; return; } }
      Swapper sw;
      if (hotbarFind(s.self, "glowstone") < 0 && !holdingLike(s.self, "glowstone")) { phase_ = Idle; return; }
      if (!sw.swapTo(g, s.self, "glowstone") && !holdingLike(s.self, "glowstone")) return; // switch pending: retry
      useOnTop(g, anchor_);
      sw.finish(g, s.self, m.bval("anchor-pearl-catch-swap-back"));
      boom_.reset();
      phase_ = Boom;
      return;
    }
    case Boom: {
      // wait for the pearl to land (entity gone) plus the detonate delay
      const EntityInfo* p = byHandle(s, pearl_);
      bool landed = !p || p->dead;
      if (!landed) return;
      if (!boom_.elapsed(rangeMs(m, "anchor-pearl-catch-detonate-delay"))) return;
      { int as = anchorState(g, anchor_); if (as < 0) return; /* not answered yet: retry */ if (!as) { phase_ = Idle; pearl_ = 0; return; } }
      float self = blastDamage(g, s, Vec3(anchor_.x + .5f, anchor_.y + .5f, anchor_.z + .5f), kPowerAnchor, blastSelf(s));
      if (m.bval("anchor-pearl-catch-anti-suicide") && self >= s.self.health) return;
      useOnTop(g, anchor_);
      markExploded(anchor_);
      phase_ = Idle; pearl_ = 0;
      return;
    }
    default: break;
    }
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("anchor-pearl-catch-render") || phase_ == Idle) return;
    Vec2 a;
    if (w2s(s, Vec3(anchor_.x + .5f, anchor_.y + .5f, anchor_.z + .5f), a))
      dl.rectOutline(Vec2(a.x - 10, a.y - 10), Vec2(a.x + 10, a.y + 10), m.cval("anchor-pearl-catch-anchor-color"), 1.5f, 3.f);
    if (phase_ >= Cover && cover_.x < 1e8f) {
      Vec2 c;
      if (w2s(s, Vec3(cover_.x + .5f, cover_.y + .5f, cover_.z + .5f), c))
        dl.rectOutline(Vec2(c.x - 8, c.y - 8), Vec2(c.x + 8, c.y + 8), m.cval("anchor-pearl-catch-safe-color"), 1.f, 2.f);
    }
    Vec2 l;
    if (w2s(s, landing_, l)) {
      dl.circle(l, 5.f, m.cval("anchor-pearl-catch-landing-color"), 24, 1.5f);
      dl.text(Vec2(l.x + 8, l.y - 6), "pearl", m.cval("anchor-pearl-catch-landing-color"), 13.f);
    }
  }
};
REGISTER_BEHAVIOR(AnchorPearlCatchB, "anchor-pearl-catch");
} // namespace

// ============================================================ Auto Crystal
namespace {
struct AutoCrystalB : Behavior {
  Timer step_;
  enum Phase { Idle, Place, Break } phase_ = Idle;
  Vec3 crystal_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (m.bval("auto-crystal-pause-on-kill")) {
      for (auto& e : s.entities)
        if (e.kind == EntKind::Player && e.dead && distTo(s, e) < 8.f) return;
    }
    const EntityInfo* t = playerTarget(s, 10.f);
    if (!t) { phase_ = Idle; return; }
    if (!m.bval("auto-crystal-in-air") && !s.self.onGround && phase_ == Idle) return;
    if (!step_.elapsed(rangeMs(m, "auto-crystal-delay"))) return;

    if (phase_ == Idle) {
      // existing crystal first
      for (auto* c : allOf(s, EntKind::Crystal, 6.f)) {
        (void)c; // crystal sits on top of its base block; hitting it needs no placement math
        phase_ = Break; step_.reset();
        return;
      }
      // place on obsidian adjacent to the target
      for (auto& c : ringCells(t->pos, 1)) {
        if (!airAt(g, c)) continue;
        if (!obbyAt(g, Vec3(c.x, c.y - 1, c.z))) continue;
        Swapper sw;
        if (!sw.swapTo(g, s.self, "end_crystal") && !holdingLike(s.self, "end_crystal")) return;
        if (m.bval("auto-crystal-head-bob")) {
          Vec3 ctr(c.x + .5f, c.y + .5f, c.z + .5f);
          float yaw, pitch; anglesTo(s.self.eye, ctr, yaw, pitch);
          rot::snap(s.self.yaw, pitch);
        }
        if (placeAt(g, c)) { crystal_ = c; phase_ = Break; step_.reset(); }
        return;
      }
      return;
    }
    // Break
    if (m.bval("auto-crystal-damage-tick") && t->hurtTime > 0) return;
    for (auto* c : allOf(s, EntKind::Crystal, 6.f)) {
      g.attack(c->handle);
      registerAttack(c->handle);
      phase_ = Idle; step_.reset();
      return;
    }
    phase_ = Idle;
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("auto-crystal-render")) return;
    for (auto* c : allOf(s, EntKind::Crystal, 8.f)) {
      Box3 b = entBox(*c, 0.1f);
      drawBox3D(dl, s, b, m.cval("auto-crystal-color"), 1.2f);
    }
  }
};
REGISTER_BEHAVIOR(AutoCrystalB, "auto-crystal");
} // namespace

// ============================================================ Auto Hit Crystal
namespace {
// Reference AutoHitCrystal: a crosshair macro. Look at a block: obsidian is
// placed on it if it isn't obsidian already, a crystal goes on the obsidian, the
// crystal is hit -- once (Single Tap), twice (Double Tap) or forever (Infinite).
// Looking at a crystal hits it straight away. Every step waits Delay; the second
// tap waits Crystal Delay. Turns itself off when done (keybind module).
struct AutoHitCrystalB : Behavior {
  Timer step_, gap_;
  uint64_t stepMs_ = 0, gapMs_ = 0;
  int stage_ = 0;   // 0 decide, 1 obsidian, 2 crystal swap, 3/5 crystal place, 4/6 hit
  Timer stuck_;     // a stage that cannot progress ends the macro

  // first solid block along the look ray, and the face the ray entered through
  static bool lookBlock(Game& g, const GameSnapshot& s, Vec3& blk, int& face) {
    Vec3 dir = mcLookDir(s.self.yaw, s.self.pitch);
    Vec3 prev = blockCoord(s.self.eye);
    for (float t = 0.05f; t <= 4.5f; t += 0.05f) {
      Vec3 c = blockCoord(s.self.eye + dir * t);
      if (c.x == prev.x && c.y == prev.y && c.z == prev.z) continue;
      if (solidAt(g, c)) {
        Vec3 d = prev - c;
        face = d.y < 0 ? 0 : d.y > 0 ? 1 : d.z < 0 ? 2 : d.z > 0 ? 3 : d.x < 0 ? 4 : 5;
        blk = c;
        return true;
      }
      prev = c;
    }
    return false;
  }
  static float boxDist(const GameSnapshot& s, const EntityInfo& e) { // eye to the entity box
    float hw = e.size.x * .5f; const Vec3& p = s.self.eye;
    float dx = std::max({e.pos.x - hw - p.x, 0.f, p.x - (e.pos.x + hw)});
    float dy = std::max({e.pos.y - p.y, 0.f, p.y - (e.pos.y + e.size.y)});
    float dz = std::max({e.pos.z - hw - p.z, 0.f, p.z - (e.pos.z + hw)});
    return std::sqrt(dx * dx + dy * dy + dz * dz);
  }
  static Vec3 faceOffset(int face) {
    static const float n[6][3] = { {0,-1,0}, {0,1,0}, {0,0,-1}, {0,0,1}, {-1,0,0}, {1,0,0} };
    return Vec3(n[face][0], n[face][1], n[face][2]);
  }
  void next(Module& m) {
    stage_++;
    step_.reset(); stepMs_ = rangeMs(m, "auto-hit-crystal-delay");
    stuck_.reset();
  }
  void done(Module& m) { stage_ = 0; client().setModuleEnabled(&m, false); }
  bool lootNear(const GameSnapshot& s, const Vec3& at) { // Pause On Kill: a fresh drop pile
    int n = 0;
    for (auto& it : s.items) if (it.pos.distTo(at) <= 15.f && it.pos.y >= std::floor(at.y)) n++;
    return n > 3;
  }
  // the crystal to hit: under the crosshair, or (Silent Rotations) sitting on the
  // obsidian we look at, within 2.7 of our eye
  const EntityInfo* crystalToHit(Game& g, const GameSnapshot& s, bool allowSilent, bool& silent) {
    silent = false;
    if (uint64_t h = g.crosshairEntity())
      if (const EntityInfo* e = byHandle(s, h)) if (e->kind == EntKind::Crystal && !e->dead) return e;
    if (!allowSilent) return nullptr;
    Vec3 blk; int face;
    if (!lookBlock(g, s, blk, face) || !obbyAt(g, blk)) return nullptr;
    Vec3 top(blk.x + .5f, blk.y + 1.f, blk.z + .5f);
    for (auto& e : s.entities)
      if (e.kind == EntKind::Crystal && !e.dead && e.pos.distTo(top) < 1.f && boxDist(s, e) <= 2.7f) {
        silent = true;
        return &e;
      }
    return nullptr;
  }
  // hit a crystal; false = nothing hittable (yet)
  bool hit(Module& m, Game& g, const GameSnapshot& s, const EntityInfo* t) {
    if (m.bval("auto-hit-crystal-perfect-timing") && t && t->hurtTime != 0) return false;
    bool silent = false;
    const EntityInfo* c = crystalToHit(g, s, m.bval("auto-hit-crystal-silent-rotations"), silent);
    if (!c) return false;
    if (m.bval("auto-hit-crystal-pause-on-kill") && lootNear(s, c->pos)) return false;
    if (!atk::mayAttack(50)) return false;
    if (silent) {
      float yaw, pitch; anglesTo(s.self.eye, Vec3(c->pos.x, c->pos.y + 0.45f, c->pos.z), yaw, pitch);
      rot::snap(s.self.yaw, pitch); // reference: only the pitch is aimed
    }
    g.attack(c->handle);
    registerAttack(c->handle);
    if (silent) rot::snap(s.self.yaw, s.self.pitch);
    return true;
  }
  void onEnable(Module& m) override { stage_ = 0; step_.t0 = 0; stuck_.reset(); gapMs_ = rangeMs(m, "auto-hit-crystal-crystal-delay"); }
  void onDisable(Module&) override { stage_ = 0; }

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused() || s.onScreen) return;
    if (!step_.elapsed(stepMs_)) return;
    if (m.bval("auto-hit-crystal-stop-in-air") && !s.self.onGround) return;
    if (s.self.usingItem) return;
    if (stage_ > 0 && stuck_.elapsed(2500)) { done(m); return; } // could not finish
    const EntityInfo* t = playerTarget(s, 10.f);
    std::string mode = m.enumVal("auto-hit-crystal-crystal");
    bool multi = mode == "Double Tap" || mode == "Infinite";
    Vec3 blk; int face = 1;
    bool onBlock = lookBlock(g, s, blk, face);

    switch (stage_) {
    case 0: {
      if (m.bval("auto-hit-crystal-sword-only") && !contains(lower(s.self.heldName), "sword")) { done(m); return; }
      uint64_t h = g.crosshairEntity();
      const EntityInfo* ce = h ? byHandle(s, h) : nullptr;
      if (ce && ce->kind == EntKind::Crystal) { // already looking at a crystal: just hit it
        if (mode == "None") { done(m); return; }
        if (hit(m, g, s, t)) done(m);
        return;
      }
      if (!onBlock) { done(m); return; }
      if (obbyAt(g, blk)) { stage_ = 2; stuck_.reset(); return; }
      if (hotbarFind(s.self, "obsidian") < 0 && !holdingLike(s.self, "obsidian")) { done(m); return; }
      Swapper sw;
      if (!sw.swapTo(g, s.self, "obsidian") && !holdingLike(s.self, "obsidian")) return; // switch pending
      sw.keep();
      next(m); // -> 1
      return;
    }
    case 1: { // obsidian on the face we look at
      if (!onBlock) { done(m); return; }
      if (obbyAt(g, blk)) { next(m); return; }
      Vec3 into = blk + faceOffset(face);
      if (!airAt(g, into)) { done(m); return; }
      if (!holdingLike(s.self, "obsidian")) return; // the switch has not landed yet
      Vec3 hitP = Vec3(blk.x + .5f, blk.y + .5f, blk.z + .5f) + faceOffset(face) * 0.5f;
      g.useItemOn(hitP, blk, face);
      next(m); // -> 2 (the crosshair now rests on the new obsidian)
      return;
    }
    case 2: { // crystal in hand
      if (hotbarFind(s.self, "end_crystal") < 0 && !holdingLike(s.self, "end_crystal")) { done(m); return; }
      Swapper sw;
      if (!sw.swapTo(g, s.self, "end_crystal") && !holdingLike(s.self, "end_crystal")) return;
      sw.keep();
      next(m); // -> 3
      return;
    }
    case 3: case 5: { // crystal on the obsidian
      if (mode == "None") { done(m); return; }
      if (stage_ == 5 && !gap_.elapsed(gapMs_)) return;
      if (!onBlock || !obbyAt(g, blk)) return; // wait for the crosshair / the block to update
      if (!airAt(g, Vec3(blk.x, blk.y + 1.f, blk.z))) return;
      if (!holdingLike(s.self, "end_crystal")) return;
      g.useItemOn(Vec3(blk.x + .5f, blk.y + 1.f, blk.z + .5f), blk, 1);
      next(m); // -> 4 / 6
      return;
    }
    case 4: case 6: { // hit it
      if (stage_ == 6 && !gap_.elapsed(gapMs_)) return;
      if (!hit(m, g, s, t)) return;
      if (stage_ == 4 && multi) { stage_ = 5; gap_.reset(); gapMs_ = rangeMs(m, "auto-hit-crystal-crystal-delay"); stuck_.reset(); return; }
      if (stage_ == 6 && mode == "Infinite") { stage_ = 5; gap_.reset(); gapMs_ = rangeMs(m, "auto-hit-crystal-crystal-delay"); stuck_.reset(); return; }
      done(m);
      return;
    }
    }
  }
};
REGISTER_BEHAVIOR(AutoHitCrystalB, "auto-hit-crystal");
} // namespace

// ============================================================ Crystal Optimizer
namespace {
struct CrystalOptimizerB : Behavior {
  std::set<uint64_t> seen_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    (void)m; (void)g;
    if (!s.inGame) return;
    // attack each crystal the instant it appears -- no reaction delay at all
    for (auto& e : s.entities) {
      if (e.kind != EntKind::Crystal || e.dead) continue;
      if (!seen_.count(e.handle)) {
        seen_.insert(e.handle);
        if (distTo(s, e) <= 4.5f) {
          g.attack(e.handle);
          registerAttack(e.handle);
        }
      }
    }
  }
};
REGISTER_BEHAVIOR(CrystalOptimizerB, "crystal-optimizer");
} // namespace

// ============================================================ Auto Obby Crystal
namespace {
struct AutoObbyCrystalB : Behavior {
  enum Phase { Idle, PlaceObby, PlaceCrystal, Break } phase_ = Idle;
  Timer step_, first_;
  uint64_t target_ = 0;
  Vec3 obby_, crystal_;
  std::vector<Vec3> cands_;
  bool hasTarget(const GameSnapshot& s, const EntityInfo** out) {
    const EntityInfo* t = byHandle(s, target_);
    if (t && !t->dead && isEnemyOf(s, *t, false) && distTo(s, *t) <= 12.f) { *out = t; return true; }
    const EntityInfo* nt = playerTarget(s, 12.f);
    if (nt) { target_ = nt->handle; *out = nt; return true; }
    return false;
  }
  void onEnable(Module&) override { phase_ = Idle; first_.reset(); }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    const EntityInfo* t = nullptr;
    if (!hasTarget(s, &t)) { phase_ = Idle; return; }
    // candidate search (also feeds the render pass)
    cands_.clear();
    float minDmg = m.fval("auto-obby-crystal-min-damage");
    float maxSelf = m.fval("auto-obby-crystal-max-self-damage");
    if (phase_ == Idle || phase_ == PlaceObby) {
      for (auto& c : ringCells(t->pos, 1)) {
        if (!airAt(g, c)) continue;
        bool existing = obbyAt(g, Vec3(c.x, c.y - 1, c.z));
        if (m.bval("auto-obby-crystal-only-existing-obby") && !existing) continue;
        PlaceTarget tmp;
        if (!existing && !placeVia(g, Vec3(c.x, c.y - 1, c.z), tmp)) continue; // need a face for the obby
        Vec3 ctr(c.x + .5f, c.y + .5f, c.z + .5f);
        // lead moving targets
        Vec3 tp = t->pos;
        if (m.bval("auto-obby-crystal-predict-target")) {
          Vec3 v = t->pos - t->prevPos;
          float lead = std::min(m.fval("auto-obby-crystal-predict-max-offset"),
                               (v * m.fval("auto-obby-crystal-predict-ticks")).length() + s.self.ping / 50.f);
          (void)lead;
          tp = t->pos + v * m.fval("auto-obby-crystal-predict-ticks");
        }
        float dmg = blastDamage(g, s, ctr, kPowerCrystal, blastTarget(*t, &tp));
        float self = blastDamage(g, s, ctr, kPowerCrystal, blastSelf(s));
        if (dmg < minDmg || self > maxSelf) continue;
        if (m.bval("auto-obby-crystal-anti-suicide") && self >= s.self.health + s.self.absorption) continue;
        cands_.push_back(c);
      }
    }
    switch (phase_) {
    case Idle: {
      if (!first_.elapsed(rangeMs(m, "auto-obby-crystal-first-action-delay"))) return;
      if (cands_.empty()) return;
      // score: damage - self, prefer-1x1 bonus (horizontally adjacent to feet)
      Vec3 best{}; float bestScore = -1e9f;
      for (auto& c : cands_) {
        Vec3 ctr(c.x + .5f, c.y + .5f, c.z + .5f);
        float score = blastDamage(g, s, ctr, kPowerCrystal, blastTarget(*t)) - blastDamage(g, s, ctr, kPowerCrystal, blastSelf(s));
        if (m.bval("auto-obby-crystal-prefer-1x1") &&
            std::abs(blockCoord(t->pos).x - c.x) + std::abs(blockCoord(t->pos).z - c.z) == 1) score += 2.f;
        if (m.bval("auto-obby-crystal-prefer-existing-obby") && obbyAt(g, Vec3(c.x, c.y - 1, c.z))) score += 1.f;
        score -= m.fval("auto-obby-crystal-yaw-change-weight") *
                 std::min(std::abs(wrapDegrees(anglesYaw(s, ctr) - s.self.yaw)), m.fval("auto-obby-crystal-yaw-change-cap"));
        if (score > bestScore) { bestScore = score; best = c; }
      }
      obby_ = Vec3(best.x, best.y - 1, best.z);
      crystal_ = best;
      if (obbyAt(g, obby_)) { phase_ = PlaceCrystal; } // existing obby: skip straight to the crystal
      else if (m.bval("auto-obby-crystal-only-existing-obby")) return;
      else phase_ = PlaceObby;
      step_.reset();
      return;
    }
    case PlaceObby: {
      if (!step_.elapsed(rangeMs(m, "auto-obby-crystal-place-delay"))) return;
      // mid-sequence aborts: target ran
      const EntityInfo* tt = byHandle(s, target_);
      if (!tt || tt->pos.distTo(t->pos) > m.fval("auto-obby-crystal-mid-sequence-movement-tolerance")) { phase_ = Idle; return; }
      if (!airAt(g, obby_)) { phase_ = PlaceCrystal; return; }
      Swapper sw;
      if (hotbarFind(s.self, "obsidian") < 0 && !holdingLike(s.self, "obsidian")) { phase_ = Idle; return; }
      if (!sw.swapTo(g, s.self, "obsidian") && !holdingLike(s.self, "obsidian")) return; // switch pending: retry
      bool silent = m.bval("auto-obby-crystal-rotate-silently");
      if (silent) { // aimed for the click only; the camera is put back right after
        float yaw, pitch; anglesTo(s.self.eye, Vec3(obby_.x + .5f, obby_.y + 1.f, obby_.z + .5f), yaw, pitch);
        if (!silentFovOk(s, yaw, m.fval("auto-obby-crystal-silent-aim-fov"))) return; // outside the Silent Aim FOV: retry next tick
        aimAction(yaw, pitch);
      }
      bool placedNow = placeAt(g, obby_);
      if (silent) silentRestore(s);
      if (placedNow) {
        sw.finish(g, s.self, m.bval("auto-obby-crystal-swap-back"));
        phase_ = PlaceCrystal; step_.reset();
      }
      return;
    }
    case PlaceCrystal: {
      if (!step_.elapsed(rangeMs(m, "auto-obby-crystal-place-delay"))) return;
      if (!obbyAt(g, obby_) || !airAt(g, crystal_)) { phase_ = Idle; return; }
      Swapper sw;
      if (hotbarFind(s.self, "end_crystal") < 0 && !holdingLike(s.self, "end_crystal")) { phase_ = Idle; return; }
      if (!sw.swapTo(g, s.self, "end_crystal") && !holdingLike(s.self, "end_crystal")) return; // switch pending: retry
      bool silent = m.bval("auto-obby-crystal-rotate-silently");
      if (silent) { // aimed for the click only; the camera is put back right after
        float yaw, pitch; anglesTo(s.self.eye, Vec3(obby_.x + .5f, obby_.y + 1.f, obby_.z + .5f), yaw, pitch);
        if (!silentFovOk(s, yaw, m.fval("auto-obby-crystal-silent-aim-fov"))) return; // outside the Silent Aim FOV: retry next tick
        aimAction(yaw, pitch);
      }
      PlaceTarget tgt;
      bool canPlace = placeVia(g, crystal_, tgt);
      if (canPlace) g.useItemOn(Vec3(obby_.x + .5f, obby_.y + 1.f, obby_.z + .5f), obby_, 1);
      if (silent) silentRestore(s);
      if (canPlace) { // crystal goes on the obsidian's top face
        sw.finish(g, s.self, m.bval("auto-obby-crystal-swap-back"));
        phase_ = Break; step_.reset();
      }
      return;
    }
    case Break: {
      std::string bm = m.enumVal("auto-obby-crystal-break-mode");
      if (bm == "Manual") return;
      if (!step_.elapsed(rangeMs(m, "auto-obby-crystal-break-delay"))) return;
      for (auto* c : allOf(s, EntKind::Crystal, 6.f)) {
        if (s.self.eye.distTo(c->pos) > m.fval("auto-obby-crystal-reach") + 1.5f) continue;
        if (bm == "SwapAttack") {
          Swapper sw;
          if (!sw.swapTo(g, s.self, "sword") && !sw.swapTo(g, s.self, "axe")) break;
        }
        Vec3 p = aimPoint(s, *c, true);
        float yaw, pitch; anglesTo(s.self.eye, p, yaw, pitch);
        bool silent = m.bval("auto-obby-crystal-rotate-silently");
        if (silent && !silentFovOk(s, yaw, m.fval("auto-obby-crystal-silent-aim-fov"))) return; // outside the FOV
        if (silent) aimAction(yaw, pitch);
        g.attack(c->handle);
        registerAttack(c->handle);
        if (silent) silentRestore(s);
        phase_ = Idle; step_.reset();
        return;
      }
      // no crystal yet: keep waiting a break-delay cycle before re-searching
      if (step_.elapsed(rangeMs(m, "auto-obby-crystal-break-delay") * 4)) { phase_ = Idle; }
      return;
    }
    }
  }
  float anglesYaw(const GameSnapshot& s, const Vec3& p) {
    float yaw, pitch; anglesTo(s.self.eye, p, yaw, pitch);
    return yaw;
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("auto-obby-crystal-render")) return;
    if (m.bval("auto-obby-crystal-render-target")) {
      if (const EntityInfo* t = byHandle(s, target_))
        drawBox3D(dl, s, entBox(*t, 0.1f), m.cval("auto-obby-crystal-target-color"), 1.5f);
    }
    if (m.bval("auto-obby-crystal-render-placement") && phase_ >= PlaceObby) {
      Vec2 a;
      if (w2s(s, Vec3(obby_.x + .5f, obby_.y + .5f, obby_.z + .5f), a))
        dl.rectOutline(Vec2(a.x - 10, a.y - 10), Vec2(a.x + 10, a.y + 10), m.cval("auto-obby-crystal-obsidian-color"), 1.5f, 3.f);
      Vec2 c;
      if (w2s(s, Vec3(crystal_.x + .5f, crystal_.y + .5f, crystal_.z + .5f), c))
        dl.rectOutline(Vec2(c.x - 8, c.y - 8), Vec2(c.x + 8, c.y + 8), m.cval("auto-obby-crystal-crystal-color"), 1.f, 2.f);
    }
    if (m.bval("auto-obby-crystal-render-candidates")) {
      int n = 0, maxC = (int)m.fval("auto-obby-crystal-max-candidates");
      for (auto& c : cands_) {
        if (n++ >= maxC) break;
        Vec2 a;
        if (w2s(s, Vec3(c.x + .5f, c.y + .5f, c.z + .5f), a))
          dl.rectOutline(Vec2(a.x - 6, a.y - 6), Vec2(a.x + 6, a.y + 6), m.cval("auto-obby-crystal-candidate-color"), 1.f, 2.f);
      }
    }
  }
};
REGISTER_BEHAVIOR(AutoObbyCrystalB, "auto-obby-crystal");
} // namespace

// ============================================================ Cart family
namespace {
struct CartShared {
  std::set<uint64_t> placed; // TNT cart entity handles we placed
  std::vector<std::pair<Vec3, uint64_t>> recent; // rail cells placed recently, with timestamp
};
inline CartShared& carts() { static CartShared c; return c; }

// Place rail at `cell` then a TNT minecart on it.
inline bool placeRailCart(Game& g, const PlayerInfo& p, const Vec3& cell, int delayTicksIgnored = 0) {
  (void)delayTicksIgnored;
  Swapper rail;
  if (!rail.swapTo(g, p, "rail") && !holdingLike(p, "rail")) return false;
  if (!placeAt(g, cell)) return false;
  Swapper cart;
  if (!cart.swapTo(g, p, "tnt_minecart") && !holdingLike(p, "tnt_minecart")) return false;
  useOnTop(g, cell); // place the cart on the rail
  carts().recent.push_back({cell, nowMs()});
  return true;
}
// Claim minecart entities that appear on rails we just placed (auto-safe-cart
// uses this to tell our carts from enemy carts).
inline void trackPlacedCarts(const GameSnapshot& s) {
  for (auto& e : s.entities) {
    if (e.dead || !contains(lower(e.typeName), "minecart")) continue;
    Vec3 c = blockCoord(e.pos);
    for (size_t i = 0; i < carts().recent.size(); i++) {
      const Vec3& r = carts().recent[i].first;
      if (std::abs(c.x - r.x) <= 1.f && std::abs(c.z - r.z) <= 1.f && std::abs(c.y - r.y) <= 1.f) {
        carts().placed.insert(e.handle);
        carts().recent.erase(carts().recent.begin() + i);
        break;
      }
    }
  }
  uint64_t now = nowMs();
  carts().recent.erase(std::remove_if(carts().recent.begin(), carts().recent.end(),
                         [now](const std::pair<Vec3, uint64_t>& r) { return now - r.second > 10000; }),
                       carts().recent.end());
}
} // namespace

namespace {
struct AutoCartB : Behavior {
  KeyEdge trigger_, overload_;
  Timer step_, odelay_;
  int stage_ = 0; // 0 idle, 1 placed, 2 swapped back
  Vec3 spot_;
  int stacked_ = 0;
  void onEnable(Module&) override { stage_ = 0; stacked_ = 0; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    int tb = m.kval("auto-cart-trigger-bind");
    int ob = m.kval("auto-cart-overload-bind");
    bool trig = tb ? trigger_.pressed(tb) : false;
    bool hold = ob ? overload_.held(ob) : false;
    // place at the predicted arrow landing while a bow is drawn (or on trigger)
    Vec3 spot(0, 1e9f, 0);
    if (m.enumVal("auto-cart-place-mode") == "Crosshair") {
      Vec3 look = mcLookDir(s.self.yaw, s.self.pitch);
      spot = blockCoord(s.self.eye + look * 4.f);
    } else if (trig || hold) {
      spot = blockCoord(s.self.pos + mcLookDir(s.self.yaw, 0) * 4.f);
    } else if (m.bval("auto-cart-on-bow-shot") && holdingBow(s)) {
      Vec3 look = mcLookDir(s.self.yaw, s.self.pitch);
      // flat-ish landing estimate: walk the arc until it dips below the eye level - 2
      Vec3 p = s.self.eye, v = look * 3.f;
      for (int i = 0; i < 60; i++) {
        v.y -= 0.05f; p = p + v;
        if (g.blockAt(p) || p.y < s.self.pos.y - 2.f) break;
      }
      spot = blockCoord(p);
    }
    if (spot.y < 1e8f && airAt(g, spot)) {
      if (placeRailCart(g, s.self, spot, (int)m.fval("auto-cart-switch-delay"))) {
        // register carts that appear on this rail next frames (auto hit uses the scan instead)
        // the shared hold remembers the pre-rail slot: release() puts the bow back
        if (m.bval("auto-cart-switch-back-to-bow") && m.bval("auto-cart-on-bow-shot")) invq::release(g, s.self);
        else invq::keep();
        spot_ = spot; stage_ = 1; step_.reset();
      }
    }
    // overload stacking
    if (hold && stage_ == 1 && odelay_.elapsed(rangeMs(m, "auto-cart-overload-delay"))) {
      if (airAt(g, spot_)) {
        Swapper cart;
        if (cart.swapTo(g, s.self, "tnt_minecart") || holdingLike(s.self, "tnt_minecart")) {
          useOnTop(g, spot_);
          stacked_++;
          if (stacked_ >= (int)m.fval("auto-cart-overload")) stacked_ = 0;
          odelay_.reset();
        }
      }
    }
    // auto-hit placed carts
    if (!m.bval("auto-cart-auto-hit-placed")) return;
    const EntityInfo* cart = findNamed(s, "minecart", m.fval("auto-cart-auto-hit-range"));
    if (!cart) return;
    if (!step_.elapsed(rangeMs(m, "auto-cart-overload-delay"))) return;
    Vec3 p = aimPoint(s, *cart, true);
    float yaw, pitch; anglesTo(s.self.eye, p, yaw, pitch);
    bool silent = m.bval("auto-cart-silent-aim");
    if (silent && !silentFovOk(s, yaw, m.fval("auto-cart-silent-aim-fov"))) return; // outside the Silent Aim FOV: not this tick
    aimAction(yaw, pitch);
    g.attack(cart->handle);
    registerAttack(cart->handle);
    if (silent) silentRestore(s); // silent: the camera never moved
    step_.reset();
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("auto-cart-render-path") || stage_ != 1) return;
    Vec2 a;
    if (w2s(s, Vec3(spot_.x + .5f, spot_.y + .5f, spot_.z + .5f), a)) {
      dl.rectOutline(Vec2(a.x - 10, a.y - 10), Vec2(a.x + 10, a.y + 10), m.cval("auto-cart-render-color"), 1.5f, 3.f);
      dl.text(Vec2(a.x + 12, a.y - 8), "cart", m.cval("auto-cart-render-color"), 13.f);
    }
  }
};
REGISTER_BEHAVIOR(AutoCartB, "auto-cart");
} // namespace

namespace {
struct CartAuraB : Behavior {
  uint64_t target_ = 0;
  Timer react_, swap_, back_;
  int stage_ = 0; // 0 idle, 1 swapped to sword, 2 hit
  Swapper sword_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    const EntityInfo* cart = findNamed(s, "minecart", 6.f);
    if (!cart) { target_ = 0; stage_ = 0; return; }
    if (target_ != cart->handle) { target_ = cart->handle; react_.reset(); stage_ = 0; }
    // acquisition FOV cone
    float ang = s.camera().angleTo(cart->pos);
    if (m.fval("cart-aura-target-fov") < 360.f && ang > m.fval("cart-aura-target-fov") * 0.5f) return;
    // aim starts immediately, only the attack waits for the reaction delay
    Vec3 p = aimPoint(s, *cart, true);
    if (m.bval("cart-aura-humanized-aim")) {
      float d = s.self.eye.distTo(cart->pos);
      p = p + Vec3(rng().next01() - .5f, rng().next01() - .5f, rng().next01() - .5f) * (0.08f + 0.12f / std::max(1.f, d));
    }
    float yaw, pitch; anglesTo(s.self.eye, p, yaw, pitch);
    rot::write(yaw, pitch, rot::Prio::Combat); // continuous lock; the manager arbitrates
    if (stage_ == 0 && react_.elapsed(rangeMs(m, "cart-aura-reaction-delay"))) {
      if (hotbarFind(s.self, "sword") < 0) stage_ = 2; // no sword, hit with whatever
      else if (sword_.swapTo(g, s.self, "sword", 3600000)) { stage_ = 1; swap_.reset(); }
      // else: switch pending, retry next tick
    }
    if (stage_ == 1 && swap_.elapsed((uint64_t)m.fval("cart-aura-swap-delay"))) {
      g.attack(cart->handle);
      registerAttack(cart->handle);
      stage_ = 2; back_.reset();
    }
    if (stage_ == 2 && back_.elapsed((uint64_t)m.fval("cart-aura-swap-back-delay"))) {
      sword_.finish(g, s.self, m.bval("cart-aura-swap-back"));
      stage_ = 0; react_.reset(); target_ = 0;
    }
  }
};
REGISTER_BEHAVIOR(CartAuraB, "cart-aura");
} // namespace

namespace {
struct CartPearlCatchB : Behavior {
  enum Phase { Idle, Place, Fire } phase_ = Idle;
  Timer step_; uint64_t pearl_ = 0; Vec3 landing_, spot_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (phase_ == Idle) {
      for (auto& e : s.entities) {
        if (e.dead || e.kind != EntKind::Projectile || !contains(lower(e.typeName), "pearl")) continue;
        Vec3 v = e.pos - e.prevPos;
        bool hit = false;
        Vec3 land = simulateLanding(e.pos, v, 0.03f, 0.f, 120, &hit);
        if (!hit) continue;
        // (TNT cart at the landing spot: only our own damage matters here)
        float self = blastDamage(g, s, land, 4.f, blastSelf(s));
        if (self > m.fval("cart-pearl-catch-max-self-damage")) continue;
        pearl_ = e.handle; landing_ = land; spot_ = blockCoord(land);
        if (!airAt(g, spot_)) continue;
        phase_ = Place; step_.reset();
        break;
      }
      return;
    }
    if (phase_ == Place) {
      if (!step_.elapsed((uint64_t)(m.fval("cart-pearl-catch-switch-delay") * 50.f))) return;
      const EntityInfo* p = byHandle(s, pearl_);
      if (p && !p->dead) return; // wait for the landing
      if (!airAt(g, spot_)) { phase_ = Idle; return; }
      if (!placeRailCart(g, s.self, spot_, (int)m.fval("cart-pearl-catch-switch-delay"))) { phase_ = Idle; return; }
      phase_ = Fire; step_.reset();
      return;
    }
    if (!step_.elapsed((uint64_t)(m.fval("cart-pearl-catch-switch-delay") * 50.f))) return;
    const EntityInfo* cart = findNamed(s, "minecart", 6.f);
    if (!cart) { phase_ = Idle; return; }
    Vec3 p = aimPoint(s, *cart, true);
    float yaw, pitch; anglesTo(s.self.eye, p, yaw, pitch);
    bool silent = m.bval("cart-pearl-catch-silent-aim");
    if (silent && !silentFovOk(s, yaw, m.fval("cart-pearl-catch-silent-aim-fov"))) return; // outside the Silent Aim FOV: not this tick
    aimAction(yaw, pitch);
    // detonate: flint & steel click on the cart when available
    Swapper fs;
    if (fs.swapTo(g, s.self, "flint")) useOnTop(g, blockCoord(cart->pos));
    g.attack(cart->handle);
    registerAttack(cart->handle);
    if (silent) silentRestore(s); // silent: the camera never moved
    phase_ = Idle; pearl_ = 0;
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("cart-pearl-catch-render") || phase_ == Idle) return;
    Vec2 a;
    if (w2s(s, Vec3(spot_.x + .5f, spot_.y + .5f, spot_.z + .5f), a))
      dl.text(a, "TNT", 0xFFFF5555, 14.f);
  }
};
REGISTER_BEHAVIOR(CartPearlCatchB, "cart-pearl-catch");
} // namespace

namespace {
struct CartRefillB : Behavior {
  KeyEdge key_;
  Timer delay_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || !snapOpen(s)) return;
    int slot = (int)m.fval("cart-refill-target-slot") - 1;
    if (slot < 0 || slot > 8) return;
    bool go = m.enumVal("cart-refill-mode") == "Always" ||
             (m.enumVal("cart-refill-mode") == "Keybind" && key_.held(m.kval("cart-refill-refill-key")));
    if (!go) return;
    const ItemStackInfo& hot = s.self.hotbar[slot];
    bool need = hot.empty || (!contains(lower(hot.itemName), "minecart") && hot.count < 4) ||
               (contains(lower(hot.itemName), "minecart") && hot.count < 4);
    if (!need) return;
    if (!delay_.elapsed((uint64_t)m.fval("cart-refill-delay"))) return;
    int src = invFind(s.self, "minecart");
    if (src < 0) return;
    g.clickSlot(src, slot, "SWAP");
    delay_.reset();
  }
  bool snapOpen(const GameSnapshot& s) { return s.onScreen; }
};
REGISTER_BEHAVIOR(CartRefillB, "cart-refill");
} // namespace

namespace {
struct CartStealerB : Behavior {
  KeyEdge key_;
  Timer delay_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || !s.onScreen) return;
    int bind = m.kval("cart-stealer-activate-key");
    if (bind && !key_.held(bind)) return;
    // container menu slots (shulker): pull every minecart stack out
    bool anyLeft = false, anyCart = false;
    int n = (int)s.containerSlots.size();
    for (int i = 0; i < n; i++) {
      if (s.containerSlots[i].empty) continue;
      bool cart = contains(lower(s.containerSlots[i].itemName), "minecart");
      if (cart) anyCart = true;
      else anyLeft = true;
    }
    if (!anyCart) return;
    if (!delay_.elapsed(rangeMs(m, "cart-stealer-delay"))) return;
    for (int i = 0; i < n; i++) {
      if (s.containerSlots[i].empty) continue;
      if (!contains(lower(s.containerSlots[i].itemName), "minecart")) continue;
      g.clickSlot(i, 0, "QUICK_MOVE");
      delay_.reset();
      return; // one pull per delay window
    }
    if (m.bval("cart-stealer-close") && !anyLeft) g.closeScreen();
  }
};
REGISTER_BEHAVIOR(CartStealerB, "cart-stealer");
} // namespace

namespace {
struct XbowCartB : Behavior {
  Timer step_;
  enum Phase { Idle, Place, Ignite, Fire } phase_ = Idle;
  Vec3 spot_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (phase_ == Idle) {
      if (!holdingLike(s.self, "crossbow")) return;
      Vec3 look = mcLookDir(s.self.yaw, s.self.pitch);
      Vec3 cell = blockCoord(s.self.eye + look * 4.f);
      if (!airAt(g, cell)) return;
      spot_ = cell; phase_ = Place; step_.reset();
      return;
    }
    if (phase_ == Place) {
      if (!step_.elapsed((uint64_t)(m.fval("xbow-cart-switch-delay") * 50.f))) return;
      if (!airAt(g, spot_)) { phase_ = Ignite; return; }
      if (placeRailCart(g, s.self, spot_, (int)m.fval("xbow-cart-switch-delay"))) {
        phase_ = Ignite; step_.reset();
      }
      return;
    }
    if (phase_ == Ignite) { // reference SWITCH_FIRE: fire on the block between us and the cart
      if (!step_.elapsed((uint64_t)(m.fval("xbow-cart-switch-delay") * 50.f))) return;
      Vec3 fire;
      if (hotbarFind(s.self, "flint_and_steel") < 0 || !fireCell(g, s, fire)) { phase_ = Fire; step_.reset(); return; } // shoot anyway
      Swapper fs;
      if (!fs.swapTo(g, s.self, "flint_and_steel") && !holdingLike(s.self, "flint_and_steel")) return; // switch pending
      useOnTop(g, Vec3(fire.x, fire.y - 1.f, fire.z)); // lights the cell above the clicked block
      phase_ = Fire; step_.reset();
      return;
    }
    if (!step_.elapsed((uint64_t)(m.fval("xbow-cart-switch-delay") * 50.f))) return;
    const EntityInfo* cart = findNamed(s, "minecart", 6.f);
    if (!cart) { finish(m); return; }
    Vec3 p = aimPoint(s, *cart, true);
    float yaw, pitch; anglesTo(s.self.eye, p, yaw, pitch);
    bool silent = m.bval("xbow-cart-silent-aim");
    if (silent && !silentFovOk(s, yaw, m.fval("xbow-cart-silent-aim-fov"))) return; // outside the Silent Aim FOV: not this tick
    aimAction(yaw, pitch);
    invq::release(g, s.self); // placeRailCart left the cart in hand: crossbow back first
    g.useItem(); // fire the charged crossbow
    if (silent) silentRestore(s); // silent: the camera never moved
    finish(m);
  }
  // the arrow must fly through fire to detonate the TNT cart: the free cell next to
  // the rail on our side (solid ground under it), else any free side of the rail
  bool fireCell(Game& g, const GameSnapshot& s, Vec3& out) {
    Vec3 d = s.self.pos - Vec3(spot_.x + .5f, s.self.pos.y, spot_.z + .5f);
    int sx = std::abs(d.x) >= std::abs(d.z) ? (d.x > 0 ? 1 : -1) : 0;
    int sz = sx == 0 ? (d.z > 0 ? 1 : -1) : 0;
    const int cand[5][2] = { {sx, sz}, {1, 0}, {-1, 0}, {0, 1}, {0, -1} };
    for (auto& c : cand) {
      Vec3 f(spot_.x + c[0], spot_.y, spot_.z + c[1]);
      if (airAt(g, f) && solidAt(g, Vec3(f.x, f.y - 1.f, f.z))) { out = f; return true; }
    }
    return false;
  }
  // one-shot: each bind press runs one rail -> cart -> fire sequence
  void finish(Module& m) { phase_ = Idle; client().setModuleEnabled(&m, false); }
  void onDisable(Module&) override { phase_ = Idle; }
};
REGISTER_BEHAVIOR(XbowCartB, "xbow-cart");
} // namespace

namespace {
struct AutoSafeCartB : Behavior {
  Timer step_;
  std::map<uint64_t, int> covered_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    trackPlacedCarts(s);
    if (!step_.elapsed(rangeMs(m, "auto-safe-cart-delay"))) return;
    float range = m.fval("auto-safe-cart-range");
    for (auto& e : s.entities) {
      if (e.dead || !contains(lower(e.typeName), "minecart")) continue;
      if (s.self.pos.distTo(e.pos) > range) continue;
      bool own = carts().placed.count(e.handle) > 0;
      std::string protect = m.enumVal("auto-safe-cart-protect");
      if (protect == "Only Self" && !own) continue;
      if (protect == "Only Enemy" && own) continue;
      float dmg = blastDamage(g, s, e.pos, tntCartPower(e), blastSelf(s));
      if (dmg < m.fval("auto-safe-cart-min-damage")) continue;
      if (dmg <= m.fval("auto-safe-cart-max-damage")) continue;
      int placed = covered_.count(e.handle) ? covered_[e.handle] : 0;
      if (placed >= (int)m.fval("auto-safe-cart-max-blocks")) continue;
      // cover the cell between the cart and us
      Vec3 cartC = blockCoord(e.pos), selfC = blockCoord(s.self.pos);
      Vec3 d = Vec3(selfC.x - cartC.x, 0, selfC.z - cartC.z);
      if (d.length() > 0.01f) d = d.normalized();
      Vec3 cell(cartC.x + (int)std::round(d.x), cartC.y, cartC.z + (int)std::round(d.z));
      if (!airAt(g, cell)) cell = Vec3(cartC.x, cartC.y + 1, cartC.z);
      if (!airAt(g, cell)) { covered_[e.handle] = (int)m.fval("auto-safe-cart-max-blocks"); continue; }
      const char* frags[] = {"log", "planks", "cobblestone", "obsidian"};
      const char* wants[4] = {
        m.bval("auto-safe-cart-blocks-logs") ? "log" : nullptr,
        m.bval("auto-safe-cart-blocks-planks") ? "planks" : nullptr,
        m.bval("auto-safe-cart-blocks-cobblestone") ? "cobblestone" : nullptr,
        m.bval("auto-safe-cart-blocks-obsidian") ? "obsidian" : nullptr,
      };
      Swapper sw;
      bool ok = false;
      for (auto* w : wants) {
        if (!w) continue;
        if (sw.swapTo(g, s.self, w) || holdingLike(s.self, w)) { ok = true; break; }
      }
      if (!ok) continue;
      if (placeAt(g, cell)) {
        covered_[e.handle] = placed + 1;
        step_.reset();
      }
      return;
    }
    // prune dead carts
    for (auto it = covered_.begin(); it != covered_.end();) {
      if (!byHandle(s, it->first)) it = covered_.erase(it);
      else ++it;
    }
  }
};
REGISTER_BEHAVIOR(AutoSafeCartB, "auto-safe-cart");
} // namespace

// ============================================================ Cobweb Placer
namespace {
struct CobwebPlacerB : Behavior {
  int pulled_ = -1, pulledHot_ = -1; // inventory slot we pulled a web from (to put it back)
  Timer delay_;
  uint64_t lastTarget_ = 0;
  int webs_ = 0;
  bool wasFalling_ = false;
  void onEnable(Module&) override { webs_ = 0; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (!delay_.elapsed(rangeMs(m, "cobweb-placer-delay"))) return;
    Vec3 cell(0, 1e9f, 0);
    std::string mode = m.enumVal("cobweb-placer-mode");
    if (mode == "Manual") {
      Vec3 look = mcLookDir(s.self.yaw, s.self.pitch);
      cell = blockCoord(s.self.eye + look * 4.f);
    } else {
      const EntityInfo* t = playerTarget(s, m.fval("cobweb-placer-target-range"));
      if (!t) { webs_ = 0; return; }
      if (t->handle != lastTarget_) { lastTarget_ = t->handle; webs_ = 0; }
      if (m.bval("cobweb-placer-only-when-falling")) {
        // walk the trajectory until it hits ground; web the landing block
        if (t->onGround) { wasFalling_ = false; return; }
        wasFalling_ = true;
        Vec3 v = t->pos - t->prevPos;
        bool hit = false;
        Vec3 land = simulateLanding(t->pos, v, 0.08f, 0.f, 100, &hit, /*living*/ true);
        if (!hit) return;
        cell = blockCoord(land);
      } else {
        Vec3 v = t->pos - t->prevPos;
        cell = blockCoord(t->pos + v * m.fval("cobweb-placer-lead-ticks"));
      }
      if (webs_ >= (int)m.fval("cobweb-placer-max-webs-per-fall")) return;
    }
    if (cell.y > 1e8f) return;
    // Head Trap: when the feet block is taken, the head-level block is the next candidate
    if (!airAt(g, cell)) {
      Vec3 head(cell.x, cell.y + 1.f, cell.z);
      if (!(m.bval("cobweb-placer-head-trap") && airAt(g, head))) return;
      cell = head;
    }
    if (clickq::pending()) return; // our inventory pull is still queued: place once it lands
    Swapper sw;
    bool have = holdingLike(s.self, "cobweb");
    if (!have && m.enumVal("cobweb-placer-swap") == "Swap") have = sw.swapTo(g, s.self, "cobweb");
    if (!have && m.bval("cobweb-placer-from-inventory")) {
      // pull one from the main inventory into the held slot through the click
      // queue; it goes out on the next safe tick and we place on a later tick
      int inv = invFind(s.self, "cobweb");
      if (inv >= 0) { clickq::submit(g, s, inv, s.self.hotbarIndex, "SWAP"); pulled_ = inv; pulledHot_ = s.self.hotbarIndex; }
      return;
    }
    if (!have) return;
    if (placeAt(g, cell)) {
      webs_++;
      delay_.reset();
      if (pulled_ >= 0) { // put the inventory stack back where it came from (queued too)
        clickq::submit(g, s, pulled_, pulledHot_, "SWAP");
        pulled_ = -1;
      } else if (m.bval("cobweb-placer-silent")) {
        sw.back(g, s.self); // silent: back the same tick, the swap is never seen
      } else if (sw.prevSlot >= 0) {
        // Switch Back right after placing: the configured Slot or the Original one
        if (m.enumVal("cobweb-placer-switch-back") == "Original") sw.back(g, s.self);
        else { sw.keep(); if (invq::hold(g, s.self, (int)m.fval("cobweb-placer-switch-slot") - 1)) invq::keep(); }
      } else {
        // Auto Switch Back (the web was already in hand): Off keeps it; Slot / Original
        std::string back = m.enumVal("cobweb-placer-auto-switch-back");
        if (back == "Original") sw.back(g, s.self);
        else {
          sw.keep();
          if (back == "Slot" && invq::hold(g, s.self, (int)m.fval("cobweb-placer-auto-switch-slot") - 1)) invq::keep();
        }
      }
      // Manual is a one-shot (a bind press drops one web at the crosshair);
      // Auto keeps watching for targets until you turn it off
      if (mode == "Manual") client().setModuleEnabled(&m, false);
    }
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("cobweb-placer-render")) return;
    const EntityInfo* t = playerTarget(s, m.fval("cobweb-placer-target-range"));
    if (!t) return;
    Vec3 v = t->pos - t->prevPos;
    Vec3 cell = blockCoord(t->pos + v * m.fval("cobweb-placer-lead-ticks"));
    Vec2 a;
    if (w2s(s, Vec3(cell.x + .5f, cell.y + .5f, cell.z + .5f), a))
      dl.rectOutline(Vec2(a.x - 8, a.y - 8), Vec2(a.x + 8, a.y + 8), m.cval("cobweb-placer-render-color"), 1.f, 2.f);
  }
};
REGISTER_BEHAVIOR(CobwebPlacerB, "cobweb-placer");
} // namespace

// ============================================================ Anti Web
namespace {
struct AntiWebB : Behavior {
  Timer step_;
  enum Phase { Idle, Water, Scoop } phase_ = Idle;
  Vec3 web_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    Vec3 feet = blockCoord(s.self.pos);
    Vec3 head = Vec3(feet.x, feet.y + 1, feet.z);
    bool inWeb = isId(itemAt(g, feet), "cobweb") ||
                (m.bval("anti-web-partial-webs") && isId(itemAt(g, head), "cobweb"));
    if (!inWeb) { phase_ = Idle; return; }
    if (!step_.elapsed(rangeMs(m, "anti-web-delay"))) return;
    web_ = isId(itemAt(g, feet), "cobweb") ? feet : head;
    std::string mode = m.enumVal("anti-web-mode");
    Swapper sw;
    bool haveBucket = holdingLike(s.self, "bucket");
    if (m.enumVal("anti-web-swap") == "Normal" && !haveBucket) haveBucket = sw.swapTo(g, s.self, "water_bucket") || sw.swapTo(g, s.self, "bucket");
    if (!haveBucket && !(holdingLike(s.self, "water_bucket"))) return;
    if (mode == "Legit") {
      // only when the web is roughly under the crosshair
      Vec3 look = mcLookDir(s.self.yaw, s.self.pitch);
      Vec3 aim = blockCoord(s.self.eye + look * 3.f);
      if (aim.x != web_.x || aim.y != web_.y || aim.z != web_.z) return;
    }
    if (phase_ == Idle) {
      // pour water over the web (the block above it spreads and washes it away)
      g.useItemOn(Vec3(web_.x + .5f, web_.y + 1.f, web_.z + .5f), web_, 1);
      phase_ = Scoop; step_.reset();
      return;
    }
    if (phase_ == Scoop) {
      // scoop the water back up
      g.useItemOn(Vec3(web_.x + .5f, web_.y + 1.f, web_.z + .5f), web_, 1);
      phase_ = Idle;
      sw.finish(g, s.self, m.bval("anti-web-swap-back"));
    }
  }
};
REGISTER_BEHAVIOR(AntiWebB, "anti-web");
} // namespace

// ============================================================ Ghost Place
namespace {
struct GhostPlaceB : Behavior {
  void onMouseButton(Module& m, int button, bool down, const GameSnapshot& snap) override {
    if (!m.enabled.load() || !down || button != 1) return;
    Game* g = client().game();
    if (!g || !snap.inGame || snap.onScreen) return;
    uint64_t ent = g->crosshairEntity();
    if (!ent) return; // no entity in the way: vanilla placement is fine
    const EntityInfo* e = byHandle(snap, ent);
    if (!e || e->kind != EntKind::Player) return;
    bool cobwebOnly = m.bval("ghost-place-cobweb-only");
    if (cobwebOnly && !holdingLike(snap.self, "cobweb")) return;
    if (!cobwebOnly && !snap.self.holdingBlock && !holdingLike(snap.self, "cobweb")) return;
    if (m.bval("ghost-place-use-offhand") && contains(lower(snap.self.offhand.itemName), "cobweb")) {}
    // place into the cell behind the entity, along our look direction
    Vec3 look = mcLookDir(snap.self.yaw, snap.self.pitch);
    Vec3 cell = blockCoord(e->pos + look * 1.2f);
    std::string blk = g->blockNameAt(Vec3(cell.x + .5f, cell.y + .5f, cell.z + .5f));
    if (!blk.empty()) return;
    placeAt(*g, cell);
  }
};
REGISTER_BEHAVIOR(GhostPlaceB, "ghost-place");
} // namespace

} // namespace grinch::bh::pfx
