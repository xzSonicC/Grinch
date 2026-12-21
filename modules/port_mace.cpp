// Ported the reference client behaviors: the mace / spear / pearl / wind-charge combat
// families (23 modules). Mechanics follow the deobfuscated Java: fall-distance
// tracked dives, randomized delay ranges per action, swap + swap-back around each
// step, silent vs legit rotations, and trajectory simulation for pearl modules.
#include "modules/port_helpers.h"
#include <cmath>
#include <vector>

namespace grinch::bh::pfx {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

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

// Fall distance since leaving the ground (peak Y tracking, the reference's fall tracker).
struct FallTracker {
  float peakY_ = 0;
  bool air_ = false;
  float update(const PlayerInfo& p) {
    if (p.onGround) { air_ = false; return 0.f; }
    if (!air_) { air_ = true; peakY_ = p.pos.y; }
    peakY_ = std::max(peakY_, p.pos.y);
    return peakY_ - p.pos.y;
  }
};

// Simulate a thrown pearl / wind charge (initial speed ~1.5 blocks/tick,
// gravity 0.03/tick, 0.99 drag). Optionally records the flight path.
inline Vec3 simulatePearl(const Vec3& pos, const Vec3& v0, int maxTicks, std::vector<Vec3>* path = nullptr) {
  Vec3 p = pos, v = v0;
  if (path) path->push_back(p);
  for (int i = 0; i < maxTicks; i++) {
    v.y -= 0.03f;
    v = v * 0.99f;
    p = p + v;
    if (path) path->push_back(p);
    if (Game* g = client().game()) {
      if (g->blockAt(p)) return p;
    }
  }
  return p;
}

// Flat 3D ring drawn through the projection helper (range circles).
inline void drawRing3D(DrawList& dl, const GameSnapshot& s, const Vec3& c, float r, uint32_t col, float th) {
  Vec2 prev;
  bool have = false;
  for (int i = 0; i <= 28; i++) {
    float a = (float)i / 28.f * 6.2831853f;
    Vec2 p;
    Vec3 w(c.x + std::cos(a) * r, c.y, c.z + std::sin(a) * r);
    if (w2s(s, w, p)) {
      if (have) dl.line(prev, p, col, th);
      prev = p;
      have = true;
    } else {
      have = false;
    }
  }
}

inline float horizDist(const Vec3& a, const Vec3& b) {
  return Vec3(a.x - b.x, 0.f, a.z - b.z).length();
}
inline uint32_t withAlpha(uint32_t rgb, float alpha255) {
  return (((uint32_t)std::max(0.f, std::min(255.f, alpha255)) & 0xFF) << 24) | (rgb & 0xFFFFFF);
}
// Prefer an enchanted mace when the enchant check matters (Breach vs Density).
inline int maceSlot(const PlayerInfo& p, bool enchantedFirst) {
  int first = -1;
  for (int i = 0; i < 9; i++) {
    if (p.hotbar[i].empty || !contains(lower(p.hotbar[i].itemName), "mace")) continue;
    if (first < 0) first = i;
    if (enchantedFirst && p.hotbar[i].enchanted) return i;
  }
  return first;
}

// ============================================================ Auto Mace
namespace {
struct AutoMaceB : Behavior {
  FallTracker fall_;
  Timer step_, back_;
  Swapper swap_;
  int stage_ = 0; // 0 idle, 1 axe out (stun slam), 2 mace hit done, 3 slammed (until we land)
  bool expanded_ = false;
  bool axeHit_ = false; // stage 1 axe swing landed (a pending mace switch must not repeat it)
  void onEnable(Module&) override { stage_ = 0; expanded_ = false; }
  void onDisable(Module& m) override {
    Game* g = client().game();
    if (expanded_ && g) g->setReach(3.f);
    expanded_ = false;
    (void)m;
  }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    float fall = fall_.update(s.self);
    const EntityInfo* t = playerTarget(s, 12.f);
    bool inRange = t && horizDist(s.self.pos, t->pos) <= m.fval("auto-mace-horizontal-target-dist");
    if (s.self.onGround) { // landed: reset sequence
      if (stage_ != 0) { swap_.back(g, s.self); stage_ = 0; }
      if (expanded_) { g.setReach(3.f); expanded_ = false; }
    }
    // one slam per fall: after the hit only the swap back remains, never a new
    // swap -> hit -> swap cycle every tick while still airborne
    if (stage_ == 2) {
      if (!m.bval("auto-mace-swap-back")) { stage_ = 3; return; }
      if (back_.elapsed((uint64_t)m.fval("auto-mace-swap-back-delay"))) { swap_.back(g, s.self); stage_ = 3; }
      return;
    }
    if (stage_ == 3) return;
    if (!inRange || fall < m.fval("auto-mace-min-fall-distance")) return;

    if (stage_ == 0) {
      if (m.bval("auto-mace-takeoff-elytra")) g.clickSlot(6, 0, "QUICK_MOVE"); // chest slot: elytra off
      bool stun = m.bval("auto-mace-stun-slam") && fall >= m.fval("auto-mace-stun-min-fall");
      if (stun && m.enumVal("auto-mace-stun-slam-mode") == "Hold Key" && !m.kval("auto-mace-stun-slam-bind"))
        stun = false;
      if (stun && m.enumVal("auto-mace-stun-slam-mode") == "Chance") {
        float ch = m.fval("auto-mace-chance");
        if (m.bval("auto-mace-scale-with-fall"))
          ch = std::min(100.f, ch * (0.5f + fall / 20.f));
        if (rng().next01() * 100.f > ch) stun = false;
      } else if (stun && m.enumVal("auto-mace-stun-slam-mode") == "Hold Key") {
        stun = client().keyDown(m.kval("auto-mace-stun-slam-bind"));
      }
      if (stun && t) {
        if (!swap_.swapTo(g, s.self, "_axe", 3600000) && !holdingLike(s.self, "_axe")) return; // held through the stun window
        stage_ = 1; axeHit_ = false;
        step_.reset();
        return;
      }
      if (!doMaceHit(m, g, s, t)) return; // swap pending: retry next tick
      return;
    }
    if (stage_ == 1) { // stun slam: axe held for the visibility window, then hit
      if (!step_.elapsed((uint64_t)(m.fval("auto-mace-axe-hold-delay") * 50.f))) return;
      if (t && !axeHit_) {
        if (!atk::mayAttack()) return; // shared swing gate: retry next tick
        if (!strike(m, g, s, *t)) return; // not aimed at / not in reach yet
        axeHit_ = true;
      }
      if (!doMaceHit(m, g, s, t)) return; // swap pending: retry next tick
      return;
    }
  }
  // hit t only when it can really be hit: under the crosshair, or (Silent Aim)
  // aimed at for the attack inside Max Yaw -- and inside reach. The camera is
  // put back right after a silent hit.
  bool strike(Module& m, Game& g, const GameSnapshot& s, const EntityInfo& t) {
    if (distTo(s, t) > reachLimit() + 0.3f + (expanded_ ? m.fval("auto-mace-hitbox-expansion") : 0.f)) return false;
    bool looking = g.crosshairEntity() == t.handle;
    bool silent = false;
    float yaw = 0, pitch = 0;
    if (!looking) {
      if (!m.bval("auto-mace-silent-aim")) return false;
      anglesTo(s.self.eye, aimPoint(s, t, true), yaw, pitch);
      if (std::abs(wrapDegrees(yaw - s.self.yaw)) > m.fval("auto-mace-max-yaw")) return false;
      silent = true;
    }
    if (silent) rot::snap(yaw, pitch);
    g.attack(t.handle);
    registerAttack(t.handle);
    if (silent) rot::snap(s.self.yaw, s.self.pitch);
    return true;
  }
  bool doMaceHit(Module& m, Game& g, const GameSnapshot& s, const EntityInfo* t) {
    int slot = maceSlot(s.self, m.bval("auto-mace-breach-check"));
    if (slot < 0 && !holdingLike(s.self, "mace")) return false;
    if (slot >= 0) {
      if (swap_.prevSlot < 0) swap_.prevSlot = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
      if (!invq::hold(g, s.self, slot, 3600000, this)) return false; // switch pending: retry next tick
    }
    if (t) {
      if (m.bval("auto-mace-expand-hitbox")) {
        g.setReach(3.f + m.fval("auto-mace-hitbox-expansion"));
        expanded_ = true;
      }
      if (m.bval("auto-mace-trigger")) {
        if (!atk::mayAttack(50)) return false; // shared swing gate: retry next tick
        if (!strike(m, g, s, *t)) return false; // mace stays in hand; hits once you face them
      }
    }
    stage_ = 2;
    back_.reset();
    return true;
  }
};
REGISTER_BEHAVIOR(AutoMaceB, "auto-mace");
} // namespace

// ============================================================ Breach Swap
namespace {
struct BreachSwapB : Behavior {
  uint64_t lastAttack_ = 0;
  Timer hold_;
  Swapper swap_;
  bool holding_ = false;
  int slotWanted_ = -1; // swap the shared manager wouldn't grant yet
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    const CombatShared& c = combat();
    if (c.attackAtMs != lastAttack_) {
      lastAttack_ = c.attackAtMs;
      const EntityInfo* t = byHandle(s, c.attackHandle);
      bool player = t && t->kind == EntKind::Player;
      slotWanted_ = -1;
      if (player && rng().next01() * 100.f <= m.fval("breach-swap-chance")) {
        int slot = maceSlot(s.self, true);
        if (slot >= 0 && slot != s.self.hotbarIndex) slotWanted_ = slot;
      }
    }
    if (slotWanted_ >= 0 && !holding_) { // retries while the switch window is busy
      swap_.prevSlot = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
      if (invq::hold(g, s.self, slotWanted_, 1000, this)) {
        slotWanted_ = -1;
        holding_ = true;
        hold_.reset();
      }
    }
    if (holding_ && hold_.elapsed(150)) { // hold the breach mace for the follow-up window
      swap_.back(g, s.self);
      holding_ = false;
    }
  }
};
REGISTER_BEHAVIOR(BreachSwapB, "breach-swap");
} // namespace

// ============================================================ Auto Re Mace
namespace {
struct AutoReMaceB : Behavior {
  uint64_t lastMaceHit_ = 0;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    const CombatShared& c = combat();
    if (holdingLike(s.self, "mace") && c.attackAtMs != lastMaceHit_)
      lastMaceHit_ = c.attackAtMs; // fresh mace contact: start re-aiming the dive
    if (s.self.onGround) return;
    if (nowMs() - lastMaceHit_ > 4000) return;
    const EntityInfo* t = playerTarget(s, 25.f);
    if (!t) return;
    // aim above them so the elytra dive re-closes
    float yaw, pitch;
    anglesTo(s.self.eye, aimPoint(s, *t, true), yaw, pitch);
    pitch -= m.fval("auto-re-mace-above-them");
    pitch = std::max(-90.f, std::min(90.f, pitch));
    // reference: the re-dive needs the glide -- Auto Elytra is switched on for it
    if (Module* ae = client().mm().byId("auto-elytra")) if (!ae->enabled.load()) client().setModuleEnabled(ae, true);
    // smoothed through the rotation manager (agent modes step it game-side from the
    // live rotation, so it no longer fights the mouse with stale absolute writes)
    float speed = 1.f + m.fval("auto-re-mace-rotation-smoothing") * 6.f;
    rot::look(yaw, pitch, rot::Prio::Combat, speed, speed);
  }
};
REGISTER_BEHAVIOR(AutoReMaceB, "auto-re-mace");
} // namespace

// ============================================================ Mace Pot
namespace {
struct MacePotB : Behavior {
  Timer step_;
  Swapper swap_;
  int thrown_ = 0;
  bool done_ = false;
  void onEnable(Module&) override { thrown_ = 0; done_ = false; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (done_) return;
    // pot while diving on a target (self-buff before the smash lands)
    const EntityInfo* t = playerTarget(s, 12.f);
    if (!t || s.self.onGround || s.self.velocity.y > -0.1f) return;
    if (!step_.elapsed((uint64_t)m.fval("mace-pot-delay"))) return;
    // find a splash potion (prefer speed/strength by display name)
    int slot = -1;
    for (int i = 0; i < 9; i++) {
      const ItemStackInfo& it = s.self.hotbar[i];
      if (it.empty || !contains(lower(it.itemName), "potion")) continue;
      std::string dn = lower(it.display);
      if (contains(dn, "speed") || contains(dn, "strength")) { slot = i; break; }
      if (slot < 0) slot = i;
    }
    if (slot < 0) return;
    if (slot != s.self.hotbarIndex) {
      if (swap_.prevSlot < 0) swap_.prevSlot = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
      if (!invq::hold(g, s.self, slot, 3600000, this)) return; // switch pending: retry next tick
    }
    float pitch = m.fval("mace-pot-pitch");
    rot::snap(s.self.yaw, pitch); // throw at our own feet while falling
    g.useItem();
    rot::snap(s.self.yaw, s.self.pitch);
    thrown_++;
    step_.reset();
    if (thrown_ >= 2) { // speed + strength
      swap_.back(g, s.self);
      done_ = true;
      if (m.bval("mace-pot-auto-disable")) m.setEnabled(false);
    }
  }
};
REGISTER_BEHAVIOR(MacePotB, "mace-pot");
} // namespace

// ============================================================ Mace Prediction
namespace {
struct MacePredictionB : Behavior {
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    const EntityInfo* t = playerTarget(s, 30.f);
    if (!t) return;
    std::string mode = m.enumVal("mace-prediction-mode");
    uint32_t boxCol = m.cval("mace-prediction-air-landing-color");
    float alpha = m.fval("mace-prediction-circle-alpha");
    Vec3 landing = t->pos;
    if (m.bval("mace-prediction-predict-air-path") && !t->onGround) {
      Vec3 p = t->pos, v = t->pos - t->prevPos;
      int maxT = (int)m.fval("mace-prediction-max-air-pred-ticks");
      std::vector<Vec3> pts;
      pts.push_back(p);
      for (int i = 0; i < maxT; i++) {
        v.y -= 0.08f; // player gravity
        p = p + v;
        pts.push_back(p);
        if (Game* g = client().game(); g && g->blockAt(Vec3(p.x, p.y - 0.1f, p.z))) break;
      }
      landing = pts.back();
      for (size_t i = 1; i < pts.size(); i++) {
        Vec2 a, b;
        if (w2s(s, pts[i - 1], a) && w2s(s, pts[i], b))
          dl.line(a, b, m.cval("mace-prediction-air-path-color"), 1.5f);
      }
      // landing marker: Box / Outline / Both
      Box3 b{Vec3(landing.x - .4f, landing.y, landing.z - .4f),
             Vec3(landing.x + .4f, landing.y + 1.8f, landing.z + .4f)};
      if (mode == "Box" || mode == "Both") drawBox3D(dl, s, b, boxCol, 1.5f);
      if (mode == "Outline" || mode == "Both") drawBox3D(dl, s, b, boxCol, 1.f);
    }
    if (m.bval("mace-prediction-predict-ground-path") && t->onGround) {
      Vec3 v = t->pos - t->prevPos;
      Vec3 p = t->pos;
      Vec2 a, b;
      if (w2s(s, p, a)) {
        for (int i = 0; i < (int)m.fval("mace-prediction-ground-pred-ticks"); i++) {
          p = p + v;
          if (w2s(s, p, b)) {
            dl.line(a, b, m.cval("mace-prediction-ground-path-color"), 1.5f);
            a = b;
          }
        }
      }
    }
    if (m.bval("mace-prediction-range-circles")) {
      uint32_t inner = withAlpha(m.cval("mace-prediction-circle-inner") & 0xFFFFFF, alpha);
      uint32_t outer = withAlpha(m.cval("mace-prediction-circle-outer") & 0xFFFFFF, alpha);
      drawRing3D(dl, s, Vec3(t->pos.x, t->pos.y + 0.05f, t->pos.z), 3.f, inner, 1.5f);
      drawRing3D(dl, s, Vec3(landing.x, landing.y + 0.05f, landing.z), 3.f, outer, 1.5f);
    }
  }
};
REGISTER_BEHAVIOR(MacePredictionB, "mace-prediction");
} // namespace

// ============================================================ Spear Mace Double Tap
namespace {
struct SpearMaceDoubleTapB : Behavior {
  FallTracker fall_;
  Timer step_;
  int stage_ = 0; // 0 idle, 1 spear hit done, 2 done
  void onEnable(Module&) override { stage_ = 0; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    float fall = fall_.update(s.self);
    if (s.self.onGround) { stage_ = 0; return; }
    if (fall < m.fval("spear-mace-double-tap-trigger-fall-distance")) return;
    const EntityInfo* t = playerTarget(s, 4.f);
    if (!t) return;
    if (stage_ == 0) {
      if (holdingLike(s.self, "spear") || hotbarFind(s.self, "spear") >= 0) {
        Swapper sw;
        if (!atk::mayAttack(50)) return; // shared swing gate: retry next tick
        if (sw.swapTo(g, s.self, "spear") || holdingLike(s.self, "spear")) {
          g.attack(t->handle);
          registerAttack(t->handle);
          stage_ = 1;
          step_.reset();
        }
      }
    } else if (stage_ == 1 && step_.elapsed(60)) {
      if (!atk::mayAttack(50)) return; // shared swing gate: retry next tick
      Swapper sw;
      if (sw.swapTo(g, s.self, "mace") || holdingLike(s.self, "mace")) {
        g.attack(t->handle);
        registerAttack(t->handle);
        stage_ = 2;
      }
    }
  }
};
REGISTER_BEHAVIOR(SpearMaceDoubleTapB, "spear-mace-double-tap");
} // namespace

// ============================================================ Shield Drain
namespace {
struct ShieldDrainB : Behavior {
  FallTracker fall_;
  Swapper swap_;
  bool swapped_ = false;
  void onDisable(Module&) override { swapped_ = false; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    float fall = fall_.update(s.self);
    const EntityInfo* t = playerTarget(s, m.fval("shield-drain-max-range"));
    bool target = t && horizDist(s.self.pos, t->pos) <= m.fval("shield-drain-horizontal-target-dist");
    if (m.bval("shield-drain-only-on-crosshair") && t)
      target = target && g.crosshairEntity() == t->handle;
    if (!target || !t) {
      if (swapped_ && m.bval("shield-drain-silent")) swap_.back(g, s.self); // target stopped shielding
      swapped_ = false;
      return;
    }
    if (m.bval("shield-drain-pause-on-ground") && s.self.onGround) return;
    if (m.fval("shield-drain-min-fall-distance") > 0.f && fall < m.fval("shield-drain-min-fall-distance")) return;
    if (m.bval("shield-drain-require-mace")) {
      if (!holdingLike(s.self, "mace") && !swapped_) {
        if (!m.bval("shield-drain-auto-swap")) return;
        if (swap_.swapTo(g, s.self, "mace")) swapped_ = true;
      }
    }
    if (!atk::mayAttack(50)) return; // shared swing gate (the burst itself is one module's tick)
    int clicks = (int)m.fval("shield-drain-clicks-per-tick");
    for (int i = 0; i < clicks; i++) g.attack(t->handle);
    registerAttack(t->handle);
  }
};
REGISTER_BEHAVIOR(ShieldDrainB, "shield-drain");
} // namespace

// ============================================================ Wind Charge Aura
namespace {
struct WindChargeAuraB : Behavior {
  Timer step_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (m.bval("wind-charge-aura-in-air-only") && s.self.onGround) return;
    float reach = m.fval("wind-charge-aura-reach");
    for (auto& e : s.entities) {
      if (e.dead || !contains(lower(e.typeName), "wind_charge")) continue;
      float d = s.self.eye.distTo(effPos(s, e));
      if (d > reach + e.size.x * 0.5f) continue;
      Vec3 p = Vec3(e.pos.x, e.pos.y + e.size.y * 0.5f, e.pos.z);
      float yaw, pitch;
      anglesTo(s.self.eye, p, yaw, pitch);
      float dyaw = wrapDegrees(yaw - s.self.yaw);
      if (std::abs(dyaw) > m.fval("wind-charge-aura-max-yaw"))
        yaw = s.self.yaw + m.fval("wind-charge-aura-max-yaw") * (dyaw > 0 ? 1.f : -1.f);
      if (m.bval("wind-charge-aura-humanized-aim")) {
        float j = 2.f / std::max(1.f, d);
        yaw += (float)rng().range(-j, j);
        pitch = std::max(-89.9f, std::min(89.9f, pitch + (float)rng().range(-j, j)));
      }
      if (!atk::mayAttack()) return; // shared swing gate: retry next tick
      rot::snap(yaw, pitch);
      g.attack(e.handle);
      registerAttack(e.handle);
      break; // one charge per tick
    }
  }
};
REGISTER_BEHAVIOR(WindChargeAuraB, "wind-charge-aura");
} // namespace

// ============================================================ Elytra Wind Charge
namespace {
struct ElytraWindChargeB : Behavior {
  Timer cool_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (s.self.onGround || s.self.velocity.y > -0.6f) return;
    if (!cool_.elapsed(500)) return;
    // near the ground? scan a few blocks below the feet
    bool nearGround = false;
    for (int k = 1; k <= 4 && !nearGround; k++)
      nearGround = g.blockAt(Vec3(s.self.pos.x, s.self.pos.y - (float)k, s.self.pos.z));
    if (!nearGround) return;
    if (!holdingLike(s.self, "wind_charge")) return; // charge must already be in hand
    rot::snap(s.self.yaw, 85.f); // straight-ish down
    g.useItem();
    rot::snap(s.self.yaw, s.self.pitch);
    cool_.reset();
  }
};
REGISTER_BEHAVIOR(ElytraWindChargeB, "elytra-wind-charge");
} // namespace

// ============================================================ Auto Pearl Catch
namespace {
struct AutoPearlCatchB : Behavior {
  Timer step_;
  Swapper pearl_, wc_;
  int stage_ = 0; // 0 pearl throw, 1 wait, 2 wind charge, 3 done
  void onEnable(Module&) override { stage_ = 0; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    bool legit = m.bval("auto-pearl-catch-legit-rotate");
    float smooth = m.fval("auto-pearl-catch-smoothing");
    auto lookUp = [&](float pitchTarget) {
      if (legit) {
        float t01 = std::max(0.f, std::min(1.f, smooth * 0.25f));
        float np = smoothAngle(s.self.pitch, pitchTarget, t01);
        rot::write(s.self.yaw, np, rot::Prio::Combat); // our curve stands; the manager arbitrates
        return std::abs(pitchTarget - s.self.pitch) < 3.f; // reached the angle
      }
      rot::snap(s.self.yaw, pitchTarget);
      return true;
    };
    if (stage_ == 0) {
      if (hotbarFind(s.self, "pearl") < 0 && !holdingLike(s.self, "pearl")) { m.setEnabled(false); return; }
      if (!pearl_.swapTo(g, s.self, "pearl") && !holdingLike(s.self, "pearl")) return; // switch pending: retry
      if (lookUp(-90.f)) {
        g.useItem();
        stage_ = 1;
        step_.reset();
      }
    } else if (stage_ == 1) {
      bool moving = s.self.velocity.length() > 0.1f;
      uint64_t delay = (uint64_t)(moving ? m.fval("auto-pearl-catch-moving-delay")
                                         : m.fval("auto-pearl-catch-wind-charge-delay"));
      if (step_.elapsed(delay)) {
        if (hotbarFind(s.self, "wind_charge") < 0 && !holdingLike(s.self, "wind_charge")) {
          pearl_.back(g, s.self);
          m.setEnabled(false);
          return;
        }
        if (!wc_.swapTo(g, s.self, "wind_charge") && !holdingLike(s.self, "wind_charge")) return; // retry
        stage_ = 2;
      }
    } else if (stage_ == 2) {
      if (lookUp(-90.f)) {
        g.useItem();
        stage_ = 3;
        wc_.back(g, s.self);
        pearl_.back(g, s.self);
        if (legit) rot::snap(s.self.yaw, 0.f); // park the camera level again
        m.setEnabled(false);
      }
    }
  }
};
REGISTER_BEHAVIOR(AutoPearlCatchB, "auto-pearl-catch");
} // namespace

// ============================================================ Diagonal Pearl Catch
namespace {
struct DiagonalPearlCatchB : Behavior {
  Timer step_;
  Swapper pearl_, wc_;
  int stage_ = 0;
  float wcPitch_ = -45.f;
  void onEnable(Module&) override { stage_ = 0; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    bool silent = m.bval("diagonal-pearl-catch-silent-aim");
    if (stage_ == 0) {
      if (hotbarFind(s.self, "pearl") < 0 && !holdingLike(s.self, "pearl")) { m.setEnabled(false); return; }
      if (!pearl_.swapTo(g, s.self, "pearl") && !holdingLike(s.self, "pearl")) return; // switch pending: retry
      wcPitch_ = -45.f;
      if (m.enumVal("diagonal-pearl-catch-mode") == "Trajectory") {
        // search the wind-charge angle that intercepts the pearl arc earliest
        Vec3 v0 = mcLookDir(s.self.yaw, -45.f) * 1.5f;
        std::vector<Vec3> pearlPath;
        simulatePearl(s.self.eye, v0, 100, &pearlPath);
        float bestD = 1e9f;
        for (float p = -20.f; p >= -80.f; p -= 5.f) {
          Vec3 w0 = mcLookDir(s.self.yaw, p) * 1.5f;
          std::vector<Vec3> wcPath;
          simulatePearl(s.self.eye, w0, 100, &wcPath);
          size_t n = std::min(pearlPath.size(), wcPath.size());
          for (size_t i = 0; i < n; i++) {
            float d = pearlPath[i].distTo(wcPath[i]);
            if (d < bestD) { bestD = d; wcPitch_ = p; }
          }
        }
      }
      float yaw = s.self.yaw;
      float dyaw = wrapDegrees(yaw - s.self.yaw);
      float cap = m.fval("diagonal-pearl-catch-max-yaw-delta");
      if (std::abs(dyaw) > cap) yaw = s.self.yaw + cap * (dyaw > 0 ? 1.f : -1.f);
      rot::snap(yaw, -45.f);
      g.useItem(); // diagonal pearl
      stage_ = 1;
      step_.reset();
    } else if (stage_ == 1 && step_.elapsed((uint64_t)m.fval("diagonal-pearl-catch-wind-charge-delay"))) {
      if (!wc_.swapTo(g, s.self, "wind_charge") && !holdingLike(s.self, "wind_charge")) {
        pearl_.back(g, s.self);
        m.setEnabled(false);
        return;
      }
      // direction must land before the use, so this is a snap in both modes
      // (legit only changes whether the camera interpolates the visible turn).
      rot::snap(s.self.yaw, wcPitch_);
      g.useItem();
      wc_.back(g, s.self);
      pearl_.back(g, s.self);
      m.setEnabled(false);
    }
  }
};
REGISTER_BEHAVIOR(DiagonalPearlCatchB, "diagonal-pearl-catch");
} // namespace

// ============================================================ Fast Pearl Catch
namespace {
struct FastPearlCatchB : Behavior {
  Swapper swap_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    bool offhand = m.enumVal("fast-pearl-catch-mode") == "Offhand";
    bool mainhandLastPearl = holdingLike(s.self, "pearl") && s.self.hotbar[s.self.hotbarIndex].count <= 1;
    if (offhand && !s.self.offhand.empty && contains(lower(s.self.offhand.itemName), "wind_charge") &&
        mainhandLastPearl) {
      // single pearl in mainhand, wind charge in offhand: after the pearl leaves,
      // the mainhand is empty so the next use comes from the offhand — no swap at all
      rot::snap(s.self.yaw, -m.fval("fast-pearl-catch-offhand-pearl-angle"));
      g.useItem();
      rot::snap(s.self.yaw, -m.fval("fast-pearl-catch-offhand-wind-charge-angle"));
      g.useItem();
      m.setEnabled(false);
      return;
    }
    // a rate-limited switch retries next tick; only a genuinely missing pearl
    // disables the module.
    if (hotbarFind(s.self, "pearl") < 0 && !holdingLike(s.self, "pearl")) { m.setEnabled(false); return; }
    if (!swap_.swapTo(g, s.self, "pearl") && !holdingLike(s.self, "pearl")) return; // switch pending: retry
    rot::snap(s.self.yaw, -m.fval("fast-pearl-catch-pearl-angle"));
    g.useItem();
    if (hotbarFind(s.self, "wind_charge") < 0 && !holdingLike(s.self, "wind_charge")) { m.setEnabled(false); return; }
    if (!swap_.swapTo(g, s.self, "wind_charge") && !holdingLike(s.self, "wind_charge")) return; // retry
    rot::snap(s.self.yaw, -m.fval("fast-pearl-catch-wind-charge-angle"));
    g.useItem(); // back-to-back: no delay between the two throws
    swap_.finish(g, s.self, m.bval("fast-pearl-catch-swap-back"));
    m.setEnabled(false);
  }
};
REGISTER_BEHAVIOR(FastPearlCatchB, "fast-pearl-catch");
} // namespace

// ============================================================ Key Wind Charge
namespace {
struct KeyWindChargeB : Behavior {
  Timer step_;
  Swapper swap_;
  int invSlot_ = -1;
  void onEnable(Module&) override { step_.reset(); }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (!step_.elapsed(rangeMs(m, "key-wind-charge-delay"))) return;
    bool silent = m.enumVal("key-wind-charge-mode") == "Silent";
    if (silent) {
      int inv = invFind(s.self, "wind_charge");
      if (inv >= 0) {
        invSlot_ = inv;
        g.clickSlot(inv, s.self.hotbarIndex, "SWAP");
      } else if (!holdingLike(s.self, "wind_charge")) {
        m.setEnabled(false);
        return;
      }
    } else if (hotbarFind(s.self, "wind_charge") < 0 && !holdingLike(s.self, "wind_charge")) {
      m.setEnabled(false);
      return;
    } else if (!swap_.swapTo(g, s.self, "wind_charge") && !holdingLike(s.self, "wind_charge")) return; // retry
    rot::snap(s.self.yaw, 80.f); // at the feet
    g.useItem();
    if (silent && invSlot_ >= 0) g.clickSlot(invSlot_, s.self.hotbarIndex, "SWAP");
    else swap_.back(g, s.self);
    m.setEnabled(false);
  }
};
REGISTER_BEHAVIOR(KeyWindChargeB, "key-wind-charge");
} // namespace

// ============================================================ Pearl Wind Charge
namespace {
// Reference PearlWindCharge: throw a pearl where you look; when it lands (the
// server teleports us -- seen here as a sudden position jump) throw a wind
// charge straight down, silently (camera put back the same frame), then jump.
struct PearlWindChargeB : Behavior {
  Timer track_;
  Swapper swap_;
  uint64_t pearlHandle_ = 0;
  bool pearlSeen_ = false;
  Vec3 lastPos_;
  int stage_ = 0; // 0 throw pearl, 1 wait for the landing
  void onEnable(Module&) override { stage_ = 0; pearlHandle_ = 0; pearlSeen_ = false; landed_ = false; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (stage_ == 0) {
      if (!holdingLike(s.self, "pearl")) {
        if (!m.bval("pearl-wind-charge-auto-swap") || hotbarFind(s.self, "pearl") < 0) { m.setEnabled(false); return; }
        swap_.swapTo(g, s.self, "pearl");
        return; // throw once the switch has landed
      }
      g.useItem(); // pearl, wherever you are looking
      stage_ = 1;
      track_.reset();
      lastPos_ = s.self.pos;
      return;
    }
    // ---- stage 1: landed = teleported (reference PlayerPositionLookS2CPacket),
    // or the pearl we watched has vanished (a very short throw)
    bool teleported = s.self.pos.distTo(lastPos_) > 2.f;
    lastPos_ = s.self.pos;
    if (!pearlHandle_) {
      for (auto& e : s.entities) {
        if (e.dead || e.kind != EntKind::Projectile || !contains(lower(e.typeName), "pearl")) continue;
        if (e.pos.distTo(s.self.eye) < 6.f) { pearlHandle_ = e.handle; pearlSeen_ = true; break; }
      }
    }
    bool vanished = false;
    if (pearlSeen_) {
      vanished = true;
      for (auto& e : s.entities)
        if (e.handle == pearlHandle_ && !e.dead) { vanished = false; break; }
    }
    if (!teleported && !vanished && !landed_) {
      if (track_.elapsed(10000)) m.setEnabled(false); // never landed: give up
      return;
    }
    // reference: always switches to the wind charge (hotbar), whatever Auto Swap says
    if (!holdingLike(s.self, "wind_charge")) {
      if (hotbarFind(s.self, "wind_charge") < 0) { m.setEnabled(false); return; }
      swap_.swapTo(g, s.self, "wind_charge");
      lastPos_ = s.self.pos; // keep the landing: re-check next tick after the switch
      landed_ = true; // the landing stands while the switch lands
      return;
    }
    rot::snap(s.self.yaw, 90.f);
    g.useItem(); // wind charge straight down
    rot::snap(s.self.yaw, s.self.pitch); // silent: the camera never moved
    if (m.bval("pearl-wind-charge-jump") && s.self.onGround) g.jump();
    swap_.back(g, s.self);
    m.setEnabled(false);
  }
  bool landed_ = false;
};
REGISTER_BEHAVIOR(PearlWindChargeB, "pearl-wind-charge");
} // namespace

// ============================================================ Short Wind Charge
namespace {
struct ShortWindChargeB : Behavior {
  Timer step_;
  Swapper swap_;
  void onEnable(Module&) override { step_.reset(); }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (!step_.elapsed(rangeMs(m, "short-wind-charge-min-delay"))) return;
    bool legit = m.enumVal("short-wind-charge-mode") == "Legit";
    if (hotbarFind(s.self, "wind_charge") < 0 && !holdingLike(s.self, "wind_charge")) {
      m.setEnabled(false);
      return;
    }
    if (!swap_.swapTo(g, s.self, "wind_charge") && !holdingLike(s.self, "wind_charge")) return; // retry
    if (m.bval("short-wind-charge-auto-jump")) g.jump();
    float pitch = m.fval("short-wind-charge-pitch-1");
    if (legit) {
      // legit still fires this tick, so the angle must land before the use; the
      // smoothing curve only shapes how far this one throw turns.
      float t01 = std::max(0.f, std::min(1.f, m.fval("short-wind-charge-smoothing") * 0.25f));
      rot::snap(s.self.yaw, smoothAngle(s.self.pitch, pitch, t01));
    } else {
      rot::snap(s.self.yaw, pitch);
    }
    g.useItem();
    swap_.finish(g, s.self, m.bval("short-wind-charge-switch-back"));
    m.setEnabled(false);
  }
};
REGISTER_BEHAVIOR(ShortWindChargeB, "short-wind-charge");
} // namespace

// ============================================================ Extended Reach
namespace {
struct ExtendedReachB : Behavior {
  uint64_t lastAttack_ = 0;
  bool active_ = false;
  void onDisable(Module&) override {
    if (Game* g = client().game()) g->setReach(3.f);
  }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame) return;
    std::string held = lower(s.self.heldName);
    bool weapon = (m.bval("extended-reach-weapons-sword") && contains(held, "sword")) ||
                 (m.bval("extended-reach-weapons-axe") && contains(held, "axe")) ||
                 (m.bval("extended-reach-weapons-mace") && contains(held, "mace"));
    if (!weapon) return;
    const CombatShared& c = combat();
    if (c.attackAtMs != lastAttack_) { // re-roll the chance per hit
      lastAttack_ = c.attackAtMs;
      active_ = rng().next01() * 100.f <= m.fval("extended-reach-chance");
    }
    g.setReach(active_ ? 4.0f : 3.0f);
  }
};
REGISTER_BEHAVIOR(ExtendedReachB, "extended-reach");
} // namespace

// ============================================================ Instant Lunge
namespace {
// One-shot: a bind press lunges once (swapping the spear in if needed), swaps
// back after the delay, then turns itself off.
struct InstantLungeB : Behavior {
  Timer back_;
  Swapper swap_;
  enum Stage { Idle, Lunge, Back } stage_ = Idle;
  void onEnable(Module&) override { stage_ = Lunge; }
  void onDisable(Module&) override { stage_ = Idle; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (stage_ == Lunge) {
      if (s.self.usingItem) return;
      if (s.self.food < 6) { client().setModuleEnabled(&m, false); return; } // reference: Lunge needs food >= 6
      if (holdingLike(s.self, "spear")) { // lunge with the spear already in hand
        g.piercingAttack(); // the jab is what triggers Lunge
        client().setModuleEnabled(&m, false);
        return;
      }
      if (hotbarFind(s.self, "spear") < 0 || !swap_.swapTo(g, s.self, "spear")) {
        client().setModuleEnabled(&m, false); // no spear: nothing to do
        return;
      }
      g.piercingAttack(); // the jab is what triggers Lunge
      stage_ = Back;
      back_.reset();
      return;
    }
    if (stage_ == Back && back_.elapsed(rangeMs(m, "instant-lunge-swap-back-delay"))) {
      swap_.finish(g, s.self, m.bval("instant-lunge-swap-back"));
      client().setModuleEnabled(&m, false);
    }
  }
};
REGISTER_BEHAVIOR(InstantLungeB, "instant-lunge");
} // namespace

// ============================================================ Spear Damage Indicator
namespace {
struct SpearDamageIndicatorB : Behavior {
  FallTracker fall_;
  uint64_t lastAttack_ = 0;
  float dmg_ = 0.f;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame) return;
    float fall = fall_.update(s.self);
    if (s.self.onGround) dmg_ = 0.f; // accumulation resets when you land
    const CombatShared& c = combat();
    if (c.attackAtMs != lastAttack_ && holdingLike(s.self, "spear")) {
      lastAttack_ = c.attackAtMs;
      dmg_ += 2.f + fall * 0.5f; // spear smash damage grows with the fall
    }
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame || dmg_ <= 0.f) return;
    char buf[48];
    snprintf(buf, sizeof(buf), "Spear %.1f", (double)dmg_);
    Vec2 ts = dl.textSize(buf, 15.f);
    dl.rectFilled(Vec2(s.windowW * 0.5f - ts.x * 0.5f - 8.f, s.windowH * 0.5f + 26.f),
                 Vec2(s.windowW * 0.5f + ts.x * 0.5f + 8.f, s.windowH * 0.5f + 26.f + ts.y + 6.f),
                 0x90111111, 6.f);
    dl.text(Vec2(s.windowW * 0.5f - ts.x * 0.5f, s.windowH * 0.5f + 29.f), buf, theme::ACCENT, 15.f);
  }
};
REGISTER_BEHAVIOR(SpearDamageIndicatorB, "spear-damage-indicator");
} // namespace

// ============================================================ Key Pearl
namespace {
struct KeyPearlB : Behavior {
  Timer step_;
  Swapper swap_;
  void onEnable(Module&) override { step_.reset(); }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (!step_.elapsed(rangeMs(m, "key-pearl-delay"))) return;
    if (!swap_.swapTo(g, s.self, "pearl") && !holdingLike(s.self, "pearl")) {
      m.setEnabled(false);
      return;
    }
    g.useItem(); // throw along the current view
    swap_.back(g, s.self);
    m.setEnabled(false);
  }
};
REGISTER_BEHAVIOR(KeyPearlB, "key-pearl");
} // namespace

// ============================================================ Short Pearl
namespace {
struct ShortPearlB : Behavior {
  Timer step_;
  Swapper swap_;
  void onEnable(Module&) override { step_.reset(); }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (!step_.elapsed(rangeMs(m, "short-pearl-min-delay"))) return;
    bool legit = m.enumVal("short-pearl-mode") == "Legit";
    if (hotbarFind(s.self, "pearl") < 0 && !holdingLike(s.self, "pearl")) {
      m.setEnabled(false);
      return;
    }
    if (!swap_.swapTo(g, s.self, "pearl") && !holdingLike(s.self, "pearl")) return; // retry
    float pitch = m.fval("short-pearl-pitch");
    if (legit) {
      // fires this tick, so the angle must land before the use (see short-wind-charge)
      float t01 = std::max(0.f, std::min(1.f, m.fval("short-pearl-smoothing") * 0.25f));
      rot::snap(s.self.yaw, smoothAngle(s.self.pitch, pitch, t01));
    } else {
      rot::snap(s.self.yaw, pitch);
    }
    g.useItem();
    swap_.finish(g, s.self, m.bval("short-pearl-switch-back"));
    m.setEnabled(false);
  }
};
REGISTER_BEHAVIOR(ShortPearlB, "short-pearl");
} // namespace

// ============================================================ Auto Short Pearl
namespace {
struct AutoShortPearlB : Behavior {
  Timer step_;
  Swapper swap_;
  uint64_t lastHurt_ = 0;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    const CombatShared& c = combat();
    if (c.lastHurtMs != lastHurt_) { // fresh knockback
      lastHurt_ = c.lastHurtMs;
      step_.reset();
    }
    if (!lastHurt_ || nowMs() - lastHurt_ > 600) return; // only right after a hit
    if (!step_.elapsed(rangeMs(m, "auto-short-pearl-delay"))) return;
    if (step_.elapsed(2000)) return; // window closed
    if (!swap_.swapTo(g, s.self, "pearl") && !holdingLike(s.self, "pearl")) return;
    rot::snap(s.self.yaw, 75.f); // at the feet
    g.useItem();
    swap_.back(g, s.self);
    lastHurt_ = 0; // one pearl per hit
  }
};
REGISTER_BEHAVIOR(AutoShortPearlB, "auto-short-pearl");
} // namespace

// ============================================================ Pearl Follow
namespace {
struct PearlFollowB : Behavior {
  Timer delay_, swapBack_;
  Swapper swap_;
  uint64_t pearlHandle_ = 0;
  Vec3 theirLanding_ = Vec3(0, 1e9f, 0);
  int stage_ = 0; // 0 scan, 1 wait delay, 2 thrown (swap-back pending), 3 done
  void onEnable(Module&) override { stage_ = 0; pearlHandle_ = 0; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (m.bval("pearl-follow-only-on-ground") && !s.self.onGround) return;
    if (stage_ == 0) {
      // an enemy pearl in flight within the thrower range
      for (auto& e : s.entities) {
        if (e.dead || e.kind != EntKind::Projectile || !contains(lower(e.typeName), "pearl")) continue;
        if (e.pos.distTo(s.self.pos) > m.fval("pearl-follow-thrower-range")) continue;
        if (m.bval("pearl-follow-target-only")) {
          // only pearls thrown by our locked target: an enemy player near its origin
          bool fromTarget = false;
          for (auto& p : s.entities) {
            if (p.kind != EntKind::Player || p.dead) continue;
            if (p.pos.distTo(e.prevPos) < 4.f) { fromTarget = true; break; }
          }
          if (!fromTarget) continue;
        }
        Vec3 v = e.pos - e.prevPos; // per-tick pearl velocity
        Vec3 landing = simulatePearl(e.pos, v, 200);
        float dUs = landing.distTo(s.self.pos);
        if (dUs > m.fval("pearl-follow-landing-range")) continue;
        if (dUs < m.fval("pearl-follow-min-landing-distance")) continue;
        pearlHandle_ = e.handle;
        theirLanding_ = landing;
        stage_ = 1;
        delay_.reset();
        break;
      }
    } else if (stage_ == 1) {
      // still flying?
      bool flying = false;
      for (auto& e : s.entities)
        if (e.handle == pearlHandle_ && !e.dead) { flying = true; break; }
      if (!flying) { stage_ = 0; return; }
      if (!delay_.elapsed(rangeMs(m, "pearl-follow-delay"))) return;
      // search a throw angle whose simulated landing matches theirs
      float yaw, pitch;
      anglesTo(s.self.eye, theirLanding_, yaw, pitch);
      float bestErr = 1e9f, bestPitch = -40.f;
      for (float p = -20.f; p >= -75.f; p -= 5.f) {
        Vec3 v0 = mcLookDir(yaw, p) * 1.5f;
        Vec3 landing = simulatePearl(s.self.eye, v0, 200);
        float err = landing.distTo(theirLanding_);
        if (err < bestErr) { bestErr = err; bestPitch = p; }
      }
      if (bestErr > m.fval("pearl-follow-max-error")) { stage_ = 0; return; }
      if (!swap_.swapTo(g, s.self, "pearl") && !holdingLike(s.self, "pearl")) { stage_ = 0; return; }
      rot::snap(yaw, bestPitch);
      g.useItem();
      rot::snap(s.self.yaw, s.self.pitch);
      stage_ = 2;
      swapBack_.reset();
    } else if (stage_ == 2) {
      if (!swapBack_.elapsed(rangeMs(m, "pearl-follow-swap-back-delay"))) return;
      swap_.back(g, s.self);
      stage_ = 3;
    } else if (stage_ == 3) {
      // re-arm only once the chased pearl is gone, so one pearl = one chase
      bool flying = false;
      for (auto& e : s.entities)
        if (e.handle == pearlHandle_ && !e.dead) { flying = true; break; }
      if (!flying) {
        stage_ = 0;
        pearlHandle_ = 0;
      }
    }
  }
};
REGISTER_BEHAVIOR(PearlFollowB, "pearl-follow");
} // namespace

// ============================================================ Pearl Trajectory
namespace {
struct PearlTrajectoryB : Behavior {
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    if (!holdingLike(s.self, "pearl")) return; // path of the pearl we would throw
    Vec3 v0 = mcLookDir(s.self.yaw, s.self.pitch) * 1.5f;
    std::vector<Vec3> path;
    Vec3 landing = simulatePearl(s.self.eye, v0, 150, &path);
    uint32_t col = m.bval("pearl-trajectory-theme-color") ? theme::ACCENT : m.cval("pearl-trajectory-line-color");
    if (m.bval("pearl-trajectory-render-line")) {
      for (size_t i = 1; i < path.size(); i++) {
        Vec2 a, b;
        if (w2s(s, path[i - 1], a) && w2s(s, path[i], b))
          dl.line(a, b, col, 1.6f);
      }
    }
    if (!m.bval("pearl-trajectory-landing-tag")) return;
    Vec2 lp;
    if (!w2s(s, landing, lp)) return;
    std::string tag = "landing";
    float size = 13.f * m.fval("pearl-trajectory-tag-scale");
    Vec2 ts = dl.textSize(tag, size);
    if (m.bval("pearl-trajectory-tag-background"))
      dl.rectFilled(Vec2(lp.x - ts.x * 0.5f - 6.f, lp.y - ts.y - 6.f),
                    Vec2(lp.x + ts.x * 0.5f + 6.f, lp.y + 4.f),
                    m.cval("pearl-trajectory-tag-bg-color"), 5.f);
    dl.text(Vec2(lp.x - ts.x * 0.5f, lp.y - ts.y - 4.f), tag, col, size);
  }
};
REGISTER_BEHAVIOR(PearlTrajectoryB, "pearl-trajectory");
} // namespace

} // namespace grinch::bh::pfx
