// Ported the reference client behaviors: the combat modules (15). Mechanics follow the
// deobfuscated Java: anatomy-band aim points with per-band selection, randomized
// cooldown thresholds, silent (packet-only) rotations with yaw caps, swap + swap-back
// around every action, shield-disable tracking, and click swallowing for anti-action.
// Where the Game interface can't express a the reference primitive (packet-level crits,
// block-placement events, target inventory), the closest native approximation is
// used and noted in a comment at the site.
#include "modules/port_helpers.h"
#include <cmath>
#include <string>
#include <vector>

namespace grinch::bh::pfx {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

namespace {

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

// Distance from our eye to the nearest point of an entity's hitbox (the reference's
// eye-to-hitbox reach check, stricter than center distance).
inline float eyeToBox(const GameSnapshot& s, const EntityInfo& e) {
  Box3 b = entBox(e, 0.f);
  Vec3 c(std::max(b.mn.x, std::min(s.self.eye.x, b.mx.x)),
         std::max(b.mn.y, std::min(s.self.eye.y, b.mx.y)),
         std::max(b.mn.z, std::min(s.self.eye.z, b.mx.z)));
  return s.self.eye.distTo(c);
}

// Attack-cooldown charge 0..1 for the held item given our last attack time.
// The reference keeps this per-module; GRINCH's shared combat state is equivalent here
// (every swing routes through registerAttack).
inline float attackCharge(const PlayerInfo& p, uint64_t lastAttackMs) {
  if (!lastAttackMs) return 1.f;
  uint64_t period = 250;
  std::string h = lower(p.heldName);
  if (contains(h, "sword")) period = 625;                       // 0.625s full charge
  else if (contains(h, "mace") || contains(h, "spear")) period = 1250;
  else if (contains(h, "axe") || contains(h, "pickaxe") || contains(h, "shovel") || contains(h, "hoe")) period = 1000;
  if (Module* o = client().mm().byId("options"))               // no-hit-delay shrinks recovery
    if (o->enabled.load() && o->bval("options-no-hit-delay")) period = 63;
  float el = (float)(nowMs() - lastAttackMs);
  return std::max(0.f, std::min(1.f, el / (float)period));
}

// kill-aura cooldown-mode threshold (%): Vanilla = full charge, MinMax = the
// lower bound, Range = a fresh roll each swing.
inline float rollThreshold(Module& m) {
  std::string mode = m.enumVal("kill-aura-cooldown-mode");
  if (mode == "Vanilla") return 100.f;
  float mn = m.fval("kill-aura-cooldown-range-min");
  float mx = m.fval("kill-aura-cooldown-range-max");
  if (mn > mx) std::swap(mn, mx);
  if (mode == "MinMax") return mn;
  return mn + (mx - mn) * (float)rng().next01();
}

// Anatomy aim: pick the enabled body band whose center is closest to our eye.
struct AimBand { float lo, hi; };
inline Vec3 anatomyAim(const GameSnapshot& s, const EntityInfo& e, const AimBand* bands, const bool* use, int n) {
  Box3 b = entBox(e, 0.f);
  Vec3 best{}; float bd = 1e9f; bool have = false;
  for (int i = 0; i < n; i++) {
    if (!use[i]) continue;
    float y = e.pos.y + e.size.y * (bands[i].lo + bands[i].hi) * 0.5f;
    Vec3 p(std::max(b.mn.x, std::min(s.self.eye.x, b.mx.x)), y,
           std::max(b.mn.z, std::min(s.self.eye.z, b.mx.z)));
    float d = s.self.eye.distTo(p);
    if (d < bd) { bd = d; best = p; have = true; }
  }
  if (!have) // empty selection: fall back to the eye-height point so the module never breaks
    return Vec3(std::max(b.mn.x, std::min(s.self.eye.x, b.mx.x)),
                e.pos.y + e.size.y * 0.85f,
                std::max(b.mn.z, std::min(s.self.eye.z, b.mx.z)));
  return best;
}

// First block our view ray hits (within 5 blocks); returns its registry name,
// "" when nothing does. blockOut receives the block's coordinates.
inline std::string raycastBlock(Game& g, const GameSnapshot& s, Vec3& blockOut) {
  Vec3 dir = mcLookDir(s.self.yaw, s.self.pitch);
  for (float t = 0.2f; t <= 5.f; t += 0.1f) {
    Vec3 q = s.self.eye + dir * t;
    std::string n = g.blockNameAt(q);
    if (!n.empty()) { blockOut = blockCoord(q); return n; }
  }
  return {};
}

// Heuristic "replaceable" blocks: things glowstone would overwrite when placed.
inline bool replaceableBlock(const std::string& n) {
  if (n.empty()) return false;
  if (n != "grass_block" && (contains(n, "grass") || n == "fern" || n == "large_fern")) return true;
  static const char* exact[] = {"snow", "water", "sweet_berry_bush", "vine", "lily_pad", "dead_bush", "moss_carpet"};
  for (const char* x : exact) if (n == x) return true;
  return false;
}

// Combat-relevant items in either hand (anti-action's ender-chest guard).
inline bool combatItem(const GameSnapshot& s) {
  std::string h = lower(s.self.heldName), o = lower(s.self.offhand.itemName);
  auto any = [](const std::string& x) {
    return contains(x, "sword") || contains(x, "axe") || contains(x, "end_crystal") ||
           x == "obsidian" || x == "crying_obsidian" || contains(x, "totem") ||
           contains(x, "experience_bottle") || contains(x, "glowstone");
  };
  return any(h) || any(o);
}

// Aim dot for kill-aura / silent-aim: project the aim point and scale the
// configured world-space size into pixels via the focal length.
inline void drawAimDot(Module& m, const GameSnapshot& s, DrawList& dl, const Vec3& p, const char* sizeId, const char* colId) {
  if (!s.inGame) return;
  Vec2 sp;
  if (!w2s(s, p, sp)) return;
  float dist = std::max(0.1f, s.self.eye.distTo(p));
  float focal = (s.windowH * 0.5f) / std::tan(s.fovY * 0.5f * 0.01745329f);
  float r = std::max(2.f, m.fval(sizeId) * focal / dist);
  dl.circleFilled(sp, r, m.cval(colId), m.cval(colId), 12);
}

// ---- predict-double-hand threat scans ------------------------------------
// Charged respawn anchors in a 5x4x5 shell around us (crystal-pop setups).
inline bool anchorThreat(Game& g, const GameSnapshot& s) {
  Vec3 base = blockCoord(s.self.pos);
  for (int dy = -1; dy <= 2; dy++)
    for (int dx = -2; dx <= 2; dx++)
      for (int dz = -2; dz <= 2; dz++) {
        Vec3 c(base.x + (float)dx + 0.5f, base.y + (float)dy + 0.5f, base.z + (float)dz + 0.5f);
        if (contains(g.blockNameAt(c), "respawn_anchor") && g.anchorChargeAt(c) > 0) return true;
      }
  return false;
}
// Fresh obsidian in the same shell (an enemy stalling for a crystal spot).
// The reference keys off placement events; block presence is the best static read.
inline bool obbyThreat(Game& g, const GameSnapshot& s) {
  Vec3 base = blockCoord(s.self.pos);
  for (int dy = -1; dy <= 2; dy++)
    for (int dx = -2; dx <= 2; dx++)
      for (int dz = -2; dz <= 2; dz++) {
        Vec3 c(base.x + (float)dx + 0.5f, base.y + (float)dy + 0.5f, base.z + (float)dz + 0.5f);
        if (g.blockNameAt(c) == "obsidian") return true;
      }
  return false;
}
inline bool crystalThreat(const GameSnapshot& s, float r) {
  for (auto& e : s.entities)
    if (e.kind == EntKind::Crystal && !e.dead && distTo(s, e) <= r) return true;
  return false;
}
// Enemy winding up a mace dive: above us, airborne, close.
inline bool maceThreat(const GameSnapshot& s) {
  for (auto& e : s.entities) {
    if (e.kind != EntKind::Player || e.dead || !isEnemyOf(s, e, false)) continue;
    if (e.pos.y > s.self.pos.y + 2.f && !e.onGround && distTo(s, e) <= 8.f) return true;
  }
  return false;
}
// A thrown pearl heading toward us (pearls read as projectiles by type name).
inline bool pearlThreat(const GameSnapshot& s, float r) {
  for (auto& e : s.entities) {
    if (e.dead || e.kind != EntKind::Projectile || !contains(lower(e.typeName), "pearl")) continue;
    if (distTo(s, e) > r) continue;
    Vec3 v = e.pos - e.prevPos;
    Vec3 to = s.self.pos - e.pos;
    if (v.length() > 0.001f && v.normalized().dot(to.normalized()) > 0.f) return true; // closing in
  }
  return false;
}

} // namespace

// ==================================================================== Anti Action
namespace {
struct AntiActionB : Behavior {
  void onMouseButton(Module& m, int button, bool down, const GameSnapshot& s) override {
    if (!m.enabled.load() || !down || !s.inGame) return;
    Game* g = client().game();
    if (!g) return;
    bool lmb = button == 0, rmb = button == 1;

    // sword-shield: clicking a shielding player with a sword wastes the hit AND
    // eats the disable-lockout window.
    if (lmb && m.bval("anti-action-sword-shield") && contains(lower(s.self.heldName), "sword")) {
      uint64_t ch = g->crosshairEntity();
      const EntityInfo* t = ch ? byHandle(s, ch) : nullptr;
      if (t && t->kind == EntKind::Player && atk::shieldUp(*t)) { client().swallowClick(); return; }
    }

    if (!rmb) return;
    std::string held = lower(s.self.heldName);

    // ground-firework: firing a firework while grounded (off-elytra) wastes it.
    // Gliding reads as onGround == false; our grounded firework is the wasted one.
    if (m.bval("anti-action-ground-firework") && contains(held, "firework")) {
      if (s.self.onGround && !contains(lower(s.self.offhand.itemName), "crossbow")) {
        client().swallowClick();
        return;
      }
    }

    if (contains(held, "glowstone")) {
      Vec3 block;
      std::string bn = raycastBlock(*g, s, block);
      bool anchor = contains(bn, "respawn_anchor");

      // double-glowstone: topping an already-charged anchor.
      if (m.bval("anti-action-double-glowstone") && anchor && !s.self.sneaking &&
          g->anchorChargeAt(block) > 0) { client().swallowClick(); return; }

      // place-glowstone: glowstone belongs on anchors only; block placements into
      // replaceable cover (grass/snow/water) otherwise.
      if (m.bval("anti-action-place-glowstone") && (!anchor || s.self.sneaking) && replaceableBlock(bn)) {
        client().swallowClick();
        return;
      }
    }

    // open-e-chest: don't open an ender chest with combat items in hand.
    if (m.bval("anti-action-open-e-chest")) {
      Vec3 block;
      if (contains(raycastBlock(*g, s, block), "ender_chest") && !s.self.sneaking && combatItem(s))
        client().swallowClick();
    }
  }
};
REGISTER_BEHAVIOR(AntiActionB, "anti-action");
} // namespace

// ==================================================================== Auto Shield
namespace {
struct AutoShieldB : Behavior {
  bool held_ = false;          // we pressed the use key
  uint64_t lockoutUntil_ = 0;  // shield-disable window (vanilla: ~5s after an axe hit)
  uint64_t lastHurtSeen_ = 0;
  Swapper sword_;
  void onDisable(Module& m) override {
    if (Game* g = client().game()) {
      if (held_) g->setKey(keys::K_MOUSE_RIGHT, false);
      sword_.back(*g, client().snap().self);
    }
    held_ = false; lockoutUntil_ = 0;
    (void)m;
  }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;

    // disable tracker: a fresh hit taken while blocking = we got axe-disabled.
    if (m.bval("auto-shield-disable-tracker") && combat().lastHurtMs != lastHurtSeen_) {
      lastHurtSeen_ = combat().lastHurtMs;
      if (held_ && nowMs() - combat().lastHurtMs < 300) lockoutUntil_ = nowMs() + 5000;
    }
    bool lockout = nowMs() < lockoutUntil_;

    bool want = false;
    if (!lockout) {
      float dist = m.fval("auto-shield-target-distance");
      float fov = m.fval("auto-shield-fov");
      float move = m.fval("auto-shield-movement-threshold");
      for (auto& e : s.entities) {
        if (e.kind != EntKind::Player || e.dead || !isEnemyOf(s, e, false)) continue;
        if (distTo(s, e) > dist) continue;
        float yaw, pitch;
        anglesTo(s.self.eye, effPos(s, e), yaw, pitch);
        if (std::abs(wrapDegrees(yaw - s.self.yaw)) > fov) continue;
        Vec3 vel = e.pos - e.prevPos; // per-tick movement: they're committing to a hit
        if (Vec3(vel.x, 0.f, vel.z).length() <= move) continue;
        want = true;
        break;
      }
      // sword cooldown correction: don't raise the shield mid-swing recovery.
      if (want && contains(lower(s.self.heldName), "sword") && lastSwingMs() &&
          attackCharge(s.self, lastSwingMs()) < (100.f - m.fval("auto-shield-sword-cooldown-correction")) / 100.f)
        want = false;
    }

    // dead time becomes offense: hold a sword while the shield is disabled.
    // swapTo every frame keeps the shared hold alive for the whole lockout.
    if (m.bval("auto-shield-swap-to-sword")) {
      if (lockout) sword_.swapTo(g, s.self, "sword", 60000);
      else if (sword_.prevSlot >= 0) sword_.back(g, s.self);
    }

    if (want != held_) {
      g.setKey(keys::K_MOUSE_RIGHT, want);
      held_ = want;
    }
  }
};
REGISTER_BEHAVIOR(AutoShieldB, "auto-shield");
} // namespace

// ==================================================================== Auto Shield Breaker
namespace {
struct AutoShieldBreakerB : Behavior {
  int stage_ = 0; // 0 idle, 1 axe out waiting to hit, 2 stun second hit pending
  uint64_t hitAt_ = 0, stunAt_ = 0, coolUntil_ = 0;
  uint64_t target_ = 0;
  Swapper axe_;
  int invSlot_ = -1, invHot_ = -1; // inventory SWAP pair (from-inventory mode)
  uint64_t clickHandle_ = 0, clickAt_ = 0; // your own left click on a shielding player

  static bool shielding(const EntityInfo& e) {
    return e.kind == EntKind::Player && !e.dead && atk::shieldUp(e);
  }
  // On Hit (reference: the attack event fires for ANY hit, yours included):
  // a left click on a shielding player counts, not only hits our modules make
  void onMouseButton(Module& m, int button, bool down, const GameSnapshot& s) override {
    if (!m.enabled.load() || button != 0 || !down || s.onScreen) return;
    Game* g = client().game();
    uint64_t h = g ? g->crosshairEntity() : 0;
    const EntityInfo* e = h ? byHandle(s, h) : nullptr;
    if (e && shielding(*e)) { clickHandle_ = h; clickAt_ = nowMs(); }
  }

  void onDisable(Module& m) override {
    if (Game* g = client().game()) restore(*g);
    (void)m;
  }
  void restore(Game& g) {
    if (axe_.prevSlot >= 0) axe_.back(g, client().snap().self);
    else if (invSlot_ >= 0) g.clickSlot(invSlot_, invHot_, "SWAP");
    invSlot_ = -1; invHot_ = -1;
    stage_ = 0; target_ = 0;
  }
  // end of a break: swap back, or (swap-back off) keep the axe in hand
  void finish(Game& g, bool swapBack) {
    if (swapBack) { restore(g); return; }
    axe_.keep();
    stage_ = 0; target_ = 0;
  }
  void doHit(Module& m, Game& g, const GameSnapshot& s, const EntityInfo& t) {
    // rotate to the target, swing, and (silent-aim) rotate back so only the
    // attack packet carries the aim.
    Vec3 p = aimPoint(s, t, true);
    float yaw, pitch;
    anglesTo(s.self.eye, p, yaw, pitch);
    float dYaw = wrapDegrees(yaw - s.self.yaw);
    float cap = m.fval("auto-shield-breaker-max-yaw");
    if (std::abs(dYaw) > cap) yaw = s.self.yaw + (dYaw > 0 ? cap : -cap);
    pitch = std::max(-89.9f, std::min(89.9f, pitch));
    float sy = s.self.yaw, sp = s.self.pitch;
    rot::snap(yaw, pitch);
    g.attack(t.handle);
    registerAttack(t.handle);
    if (m.bval("auto-shield-breaker-silent-aim")) rot::snap(sy, sp);
  }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    uint64_t now = nowMs();

    if (stage_ == 0) {
      if (now < coolUntil_) return;
      const EntityInfo* t = nullptr;
      if (m.enumVal("auto-shield-breaker-mode") == "On Hit") {
        // triggered by our own hit landing on a shielding player
        if (combat().attackAtMs && now - combat().attackAtMs < 300) {
          const EntityInfo* hit = byHandle(s, combat().attackHandle);
          if (hit && shielding(*hit)) t = hit;
        }
        if (!t && clickHandle_ && now - clickAt_ < 300) {
          const EntityInfo* hit = byHandle(s, clickHandle_);
          if (hit && shielding(*hit)) t = hit;
        }
        clickHandle_ = 0;
      } else {
        // Automatic: any shielding enemy inside axe reach
        for (auto& e : s.entities)
          if (shielding(e) && isEnemyOf(s, e, false) && distTo(s, e) <= 3.5f) { t = &e; break; }
      }
      if (!t || atk::shieldClaimed(t->handle)) return;
      if (rng().next01() * 100.f > m.fval("auto-shield-breaker-chance")) { coolUntil_ = now + 200; return; }

      // axe out: hotbar first, then a silent SWAP from the inventory
      // (held until finish(): the hit delay may outlast the default hold)
      bool haveAxe = axe_.swapTo(g, s.self, "_axe", 3600000) || holdingLike(s.self, "_axe");
      if (!haveAxe && hotbarFind(s.self, "_axe") >= 0) return; // switch pending: retry next tick
      if (!haveAxe && m.bval("auto-shield-breaker-from-inventory")) {
        int inv = invFind(s.self, "_axe");
        if (inv >= 0) { invSlot_ = inv; invHot_ = s.self.hotbarIndex; swapToHotbar(g, inv, s.self.hotbarIndex); haveAxe = true; }
      }
      if (!haveAxe) return;
      target_ = t->handle;
      atk::claimShield(target_);
      hitAt_ = now + rangeMs(m, "auto-shield-breaker-hit-delay");
      stage_ = 1;
      return;
    }

    if (stage_ == 1 && now >= hitAt_) {
      const EntityInfo* t = byHandle(s, target_);
      if (!t || t->dead) {
        finish(g, m.bval("auto-shield-breaker-swap-back"));
        coolUntil_ = now + rangeMs(m, "auto-shield-breaker-break-cooldown");
        return;
      }
      if (!atk::mayAttack()) return; // shared swing gate: retry next tick
      doHit(m, g, s, *t);
      if (m.bval("auto-shield-breaker-stun")) { stunAt_ = now + 150; stage_ = 2; return; }
      finish(g, m.bval("auto-shield-breaker-swap-back"));
      coolUntil_ = now + rangeMs(m, "auto-shield-breaker-break-cooldown");
      return;
    }

    if (stage_ == 2 && now >= stunAt_) {
      const EntityInfo* t = byHandle(s, target_);
      if (!atk::mayAttack()) return; // shared swing gate: retry next tick
      if (t && !t->dead) doHit(m, g, s, *t); // the stun follow-up inside the disable lockout
      finish(g, m.bval("auto-shield-breaker-swap-back"));
      coolUntil_ = now + rangeMs(m, "auto-shield-breaker-break-cooldown");
    }
  }
};
REGISTER_BEHAVIOR(AutoShieldBreakerB, "auto-shield-breaker");
} // namespace

// ==================================================================== Shield Breaker 2
// Attribute swap on a blocked hit. The server takes the shield break from the item
// held when the attack packet arrives, but only refreshes the damage attributes on
// its next tick: axe in + hit sent as one unit deals your weapon's damage and still
// breaks the shield. A delay between the swap and the hit would lose that, so the
// randomized delays sit before the pair and before the swap back.
namespace {
struct ShieldBreaker2B : Behavior {
  enum Stage { Idle, Armed, Holding } stage_ = Idle;
  uint64_t lastHit_ = 0, target_ = 0, fireAt_ = 0, giveUpAt_ = 0, backAt_ = 0, coolUntil_ = 0;
  Swapper axe_;

  // a shield only stops hits from the front half of the holder's view
  static bool blocking(const GameSnapshot& s, const EntityInfo& e) {
    if (!AutoShieldBreakerB::shielding(e)) return false;
    Vec3 to(s.self.pos.x - e.pos.x, 0, s.self.pos.z - e.pos.z);
    Vec3 look = mcLookDir(e.yaw, 0.f);
    return to.x * look.x + to.z * look.z > 0.f;
  }
  void onEnable(Module&) override { stage_ = Idle; lastHit_ = combat().attackAtMs; }
  void onDisable(Module&) override {
    if (stage_ == Holding)
      if (Game* g = client().game()) axe_.back(*g, client().snap().self);
    stage_ = Idle;
  }
  // frame pass, not tick: the 20 Hz tick pass would round these delays to 50 ms
  void frame(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    uint64_t now = nowMs();
    if (stage_ == Holding) {
      if (now < backAt_) return;
      axe_.back(g, s.self);
      stage_ = Idle;
      return;
    }
    if (!s.inGame || client().gameplayPaused()) { stage_ = Idle; return; }

    uint64_t hitAt = combat().attackAtMs;
    if (hitAt != lastHit_) { // a hit landed: yours or another module's
      lastHit_ = hitAt;
      const EntityInfo* t = byHandle(s, combat().attackHandle);
      // holding an axe already: that hit broke the shield by itself
      if (stage_ == Idle && now >= coolUntil_ && t && blocking(s, *t) && isEnemyOf(s, *t, false) &&
          !holdingLike(s.self, "_axe") && !atk::shieldClaimed(t->handle) &&
          rng().next01() * 100.f >= m.fval("shield-breaker-2-fail-chance")) {
        atk::claimShield(t->handle);
        target_ = t->handle;
        fireAt_ = now + rangeMs(m, "shield-breaker-2-hit-delay");
        giveUpAt_ = fireAt_ + 400;
        stage_ = Armed;
      }
    }
    if (stage_ != Armed || now < fireAt_) return;

    const EntityInfo* t = byHandle(s, target_);
    int slot = hotbarFind(s.self, "_axe");
    if (now > giveUpAt_ || !t || !blocking(s, *t) || distTo(s, *t) > 3.5f || slot < 0 || holdingLike(s.self, "_axe")) {
      stage_ = Idle;
      return;
    }
    // take turns: another module's swap or swing goes first
    if (invq::originalSlot() >= 0 || !atk::mayAttack(40)) return;

    uint64_t back = rangeMs(m, "shield-breaker-2-swap-back-delay");
    if (back == 0) {
      g.swapAttack(t->handle, slot, true);
      stage_ = Idle;
    } else {
      if (!axe_.swapTo(g, s.self, "_axe", back + 1000)) return; // switch window busy: retry
      g.swapAttack(t->handle, slot, false);
      backAt_ = now + back;
      stage_ = Holding;
    }
    registerFollowUp();
    coolUntil_ = now + rangeMs(m, "shield-breaker-2-cooldown");
  }
};
REGISTER_BEHAVIOR(ShieldBreaker2B, "shield-breaker-2");
} // namespace

// ==================================================================== Shield Breaker 3
// The hit you were making is the shield break, no extra hit is sent. A click on a
// blocking player swaps to the axe before the game handles that click (hotbar first,
// attack after, in the same client tick). A module's hit (Triggerbot, Auto Clicker)
// comes through takeHit and leaves together with the axe swap. Then an optional stun
// hit, then back to your slot.
namespace {
struct ShieldBreaker3B : Behavior {
  enum Stage { Idle, Holding, Stun, SwapBack } stage_ = Idle;
  uint64_t target_ = 0, armedAt_ = 0, stunAt_ = 0, backAt_ = 0;
  int slot_ = -1;
  Swapper axe_;

  void onMouseButton(Module& m, int button, bool down, const GameSnapshot& s) override {
    if (!m.enabled.load() || button != 0 || !down || !s.inGame || s.onScreen) return;
    Game* g = client().game();
    uint64_t h = g ? g->crosshairEntity() : 0;
    const EntityInfo* t = h ? byHandle(s, h) : nullptr;
    if (!t || !ShieldBreaker2B::blocking(s, *t) || !isEnemyOf(s, *t, false)) return;
    if (stage_ == Holding || stage_ == SwapBack) { // still on the axe: this click is another try
      target_ = h;
      armedAt_ = nowMs();
      stage_ = Holding;
      return;
    }
    if (stage_ != Idle) return;
    int slot = hotbarFind(s.self, "_axe");
    if (slot < 0 || holdingLike(s.self, "_axe")) return;
    if (invq::originalSlot() >= 0 || atk::shieldClaimed(h)) return; // another module is on it
    if (rng().next01() * 100.f < m.fval("shield-breaker-3-fail-chance")) return;
    if (!axe_.swapTo(*g, s.self, "_axe", 5000)) return; // switch window busy: this click stays a normal hit
    atk::claimShield(h);
    target_ = h;
    slot_ = slot;
    armedAt_ = nowMs();
    stage_ = Holding;
  }
  int takeHit(Module& m, Game& g, const GameSnapshot& s, const EntityInfo& t) override {
    if (stage_ != Idle || !ShieldBreaker2B::blocking(s, t) || !isEnemyOf(s, t, false)) return 0;
    int slot = hotbarFind(s.self, "_axe");
    if (slot < 0 || holdingLike(s.self, "_axe")) return 0;
    if (invq::originalSlot() >= 0 || atk::shieldClaimed(t.handle)) return 0; // another module is on it
    if (rng().next01() * 100.f < m.fval("shield-breaker-3-fail-chance")) return 0;
    if (!axe_.swapTo(g, s.self, "_axe", 5000)) return 2; // switch window busy: the hit waits a tick
    g.swapAttack(t.handle, slot, false);
    atk::claimShield(t.handle);
    target_ = t.handle;
    slot_ = slot;
    armedAt_ = nowMs();
    stage_ = Holding;
    return 1;
  }
  void onDisable(Module&) override {
    if (stage_ != Idle)
      if (Game* g = client().game()) axe_.back(*g, client().snap().self);
    stage_ = Idle;
  }
  void toSwapBack(Module& m, uint64_t now) {
    backAt_ = now + rangeMs(m, "shield-breaker-3-swap-back-delay");
    stage_ = SwapBack;
  }
  // frame pass, not tick: the 20 Hz tick pass would round these delays to 50 ms
  void frame(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load() || stage_ == Idle) return;
    uint64_t now = nowMs();
    if (!s.inGame || client().gameplayPaused() || s.self.health <= 0.f) { // never left waiting on the axe
      axe_.back(g, s.self);
      stage_ = Idle;
      return;
    }
    if (now - armedAt_ > 250 && s.self.hotbarIndex != slot_) { // moved off the axe (past the snapshot lag)
      if (invq::wantedSlot() == slot_) axe_.keep(); // you switched: your slot stays
      else axe_.prevSlot = -1;                      // another module's hold: its release restores
      stage_ = Idle;
      return;
    }
    const EntityInfo* t = byHandle(s, target_);
    bool alive = t && !t->dead;
    switch (stage_) {
    case Holding:
      if (alive && atk::shieldUp(*t)) { // no break (missed, or it never reached the shield): don't stay on the axe
        if (now - armedAt_ > (uint64_t)m.fval("shield-breaker-3-max-hold")) toSwapBack(m, now);
        return;
      }
      if (alive && rng().next01() * 100.f < m.fval("shield-breaker-3-stun-chance")) {
        stunAt_ = now + rangeMs(m, "shield-breaker-3-stun-delay");
        stage_ = Stun;
      } else toSwapBack(m, now);
      return;
    case Stun:
      if (now < stunAt_) return;
      // still the player you broke, still under the crosshair: never a blind swing
      if (!alive || g.crosshairEntity() != target_ || distTo(s, *t) > 3.5f || now > stunAt_ + 300) {
        toSwapBack(m, now);
        return;
      }
      if (!atk::mayAttack(40)) return; // another module just swung: take turns
      g.attack(target_);
      registerFollowUp();
      toSwapBack(m, now);
      return;
    case SwapBack:
      if (now < backAt_) return;
      if (client().mouseDown(0) && now - armedAt_ < 1500) return; // waits for release, but not forever
      axe_.back(g, s.self);
      stage_ = Idle;
      return;
    default:
      return;
    }
  }
};
REGISTER_BEHAVIOR(ShieldBreaker3B, "shield-breaker-3");
} // namespace

// ==================================================================== Criticals
namespace {
struct CriticalsB : Behavior {
  // Manual-click crits (kill-aura consults this module for its own swings).
  // Our WndProc runs before the game sees the click, so the jump lands first;
  // the very first hit of a fresh combo may not crit but the hit while falling
  // does — the natural rhythm of the reference's Legit/Minimal modes. Silent mode is
  // packet-level crits (onGround flag on the attack), which the Game interface
  // can't fake; kill-aura treats Silent as "hit immediately, no jump".
  void onMouseButton(Module& m, int button, bool down, const GameSnapshot& s) override {
    if (!m.enabled.load() || !down || button != 0 || !s.inGame) return;
    std::string mode = m.enumVal("criticals-mode");
    if (mode == "Silent") return;
    Game* g = client().game();
    if (!g) return;
    if (g->crosshairEntity() == 0) return; // only clicks that will land
    if (!s.self.onGround) return;          // already airborne: this hit can crit
    g->jump();
    if (mode == "Minimal") g->scaleVelocity(1.f, 0.45f, 1.f); // flatter crit hop
  }
};
REGISTER_BEHAVIOR(CriticalsB, "criticals");
} // namespace

// ==================================================================== Hit Flick
namespace {
struct HitFlickB : Behavior {
  uint64_t lastAttack_ = 0;
  float flick_ = 0.f;     // yaw delta we applied (degrees)
  uint64_t restoreAt_ = 0;
  bool flicked_ = false;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (combat().attackAtMs != lastAttack_) { // fresh attack
      lastAttack_ = combat().attackAtMs;
      const EntityInfo* t = byHandle(s, combat().attackHandle);
      if (t && (!m.bval("hit-flick-players-only") || t->kind == EntKind::Player)) {
        if (!m.bval("hit-flick-require-sprint") || s.self.sprinting) {
          float ang = (float)rng().range(m.fval("hit-flick-min-angle"), m.fval("hit-flick-max-angle"));
          std::string dir = m.enumVal("hit-flick-direction");
          float sign = dir == "Left" ? -1.f : dir == "Right" ? 1.f : (rng().next01() < 0.5f ? -1.f : 1.f);
          flick_ = sign * ang;
          rot::snap(s.self.yaw + flick_, s.self.pitch);
          restoreAt_ = nowMs() + 80;
          flicked_ = true;
        }
      }
    }
    if (flicked_ && nowMs() >= restoreAt_) {
      // subtract the same delta: whatever the user did with the mouse during the
      // flick is preserved on top of it.
      rot::snap(s.self.yaw - flick_, s.self.pitch);
      flicked_ = false;
    }
  }
  void onDisable(Module& m) override { flicked_ = false; lastAttack_ = 0; (void)m; }
};
REGISTER_BEHAVIOR(HitFlickB, "hit-flick");
} // namespace

// ==================================================================== Hitboxes
namespace {
struct HitboxesB : Behavior {
  bool expanded_ = false;
  void onDisable(Module& m) override {
    // last-enabled wins: the reach module reapplies its own value on its tick.
    Game* g = client().game();
    if (expanded_ && g) g->setReach(3.f);
    expanded_ = false;
    (void)m;
  }
  float effExpand(Module& m) const {
    float e = m.fval("hitboxes-expand");
    // Grim/Vulcan profiles only tolerate ~0.3 before the trade flags.
    if (m.enumVal("hitboxes-anti-cheat") == "Grim/Vulcan") e = std::min(e, 0.3f);
    return e;
  }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    float ex = effExpand(m);
    float dist = m.fval("hitboxes-distance");
    bool playersOnly = m.bval("hitboxes-player-only");
    bool any = false;
    for (auto& e : s.entities) {
      if (e.dead || e.kind == EntKind::Item) continue;
      if (playersOnly && e.kind != EntKind::Player) continue;
      if (!isEnemyOf(s, e, false)) continue;
      if (distTo(s, e) <= dist) { any = true; break; }
    }
    // interaction-range expansion (the hit-from-farther half of the trade; the
    // aim leniency half is the rendered box + our aim helpers).
    if (any) { g.setReach(3.f + ex); expanded_ = true; }
    else if (expanded_) { g.setReach(3.f); expanded_ = false; }
  }
  // Reference Hitboxes: a left click that misses the real hitbox but crosses
  // the expanded one becomes a silent hit on that target. Ignore Walls skips
  // the eye-to-eye sight check; Skip Shielding leaves raised shields alone.
  void onMouseButton(Module& m, int button, bool down, const GameSnapshot& s) override {
    if (!m.enabled.load() || button != 0 || !down || !s.inGame || s.onScreen) return;
    Game* g = client().game();
    if (!g || g->crosshairEntity()) return; // the real hit lands by itself
    float ex = effExpand(m), reach = reachLimit();
    Vec3 eye = s.self.eye, dir = mcLookDir(s.self.yaw, s.self.pitch);
    const EntityInfo* best = nullptr;
    float bestT = 1e9f;
    for (auto& e : s.entities) {
      if (e.dead || e.kind == EntKind::Item) continue;
      if (m.bval("hitboxes-player-only") && e.kind != EntKind::Player) continue;
      if (!isEnemyOf(s, e, false) && e.kind == EntKind::Player) continue;
      if (distTo(s, e) > m.fval("hitboxes-distance")) continue;
      if (m.bval("hitboxes-skip-shielding") && atk::shieldUp(e)) continue;
      Box3 b = entBox(e, ex); // slab test: where does the look ray enter the expanded box?
      float t0 = 0.f, t1 = reach;
      const float o[3] = { eye.x, eye.y, eye.z }, d[3] = { dir.x, dir.y, dir.z };
      const float mn[3] = { b.mn.x, b.mn.y, b.mn.z }, mx[3] = { b.mx.x, b.mx.y, b.mx.z };
      bool hit = true;
      for (int k = 0; k < 3 && hit; k++) {
        if (std::abs(d[k]) < 1e-6f) { if (o[k] < mn[k] || o[k] > mx[k]) hit = false; continue; }
        float a = (mn[k] - o[k]) / d[k], c = (mx[k] - o[k]) / d[k];
        if (a > c) std::swap(a, c);
        t0 = std::max(t0, a); t1 = std::min(t1, c);
        if (t0 > t1) hit = false;
      }
      if (!hit || t0 >= bestT) continue;
      Vec3 theirEye(e.pos.x, e.pos.y + e.size.y * 0.85f, e.pos.z);
      if (!m.bval("hitboxes-ignore-walls") && rayBlocked(*g, eye, theirEye)) continue; // canSee
      best = &e; bestT = t0;
    }
    if (!best) return;
    float yaw, pitch;
    anglesTo(eye, aimPoint(s, *best, true), yaw, pitch);
    aimAction(yaw, pitch); // silent: aimed for the hit only
    g->attack(best->handle);
    registerAttack(best->handle);
    silentRestore(s);
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("hitboxes-render-hitboxes") || !s.inGame) return;
    float ex = effExpand(m);
    float dist = m.fval("hitboxes-distance");
    bool playersOnly = m.bval("hitboxes-player-only");
    for (auto& e : s.entities) {
      if (e.dead || e.kind == EntKind::Item) continue;
      if (playersOnly && e.kind != EntKind::Player) continue;
      if (!isEnemyOf(s, e, true)) continue;
      if (distTo(s, e) > dist) continue;
      // ignore-walls is inherent (interaction range is LOS-agnostic) and
      // skip-shielding concerns silent hits, not rendering — both draw the same box.
      drawBox3D(dl, s, entBox(e, ex), entityColor(s, e, theme::ACCENT), 1.5f);
    }
  }
};
REGISTER_BEHAVIOR(HitboxesB, "hitboxes");
} // namespace

// ==================================================================== Instant Crossbow
namespace {
struct InstantCrossbowB : Behavior {
  bool done_ = false;          // swapped out
  bool wasUsing_ = false;      // crossbow charge was held last tick
  bool fired_ = false;         // release seen, restore scheduled
  uint64_t backAt_ = 0;
  int prevSlot_ = -1;          // hotbar restore
  int invSlot_ = -1, invHot_ = -1; // inventory SWAP pair

  void onEnable(Module& m) override { reset(); (void)m; }
  void onDisable(Module& m) override { reset(); (void)m; }
  void reset() { done_ = false; wasUsing_ = false; fired_ = false; prevSlot_ = -1; invSlot_ = -1; invHot_ = -1; backAt_ = 0; }

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load() || !s.inGame || client().gameplayPaused()) return;

    if (!done_) {
      // one-shot: silently swap the crossbow in the moment the module arms.
      int slot = hotbarFind(s.self, "crossbow");
      if (slot >= 0) {
        prevSlot_ = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
        invq::hold(g, s.self, slot, 3600000, this); // held until the shot restores it
        done_ = true;
      } else if (m.bval("instant-crossbow-from-inventory")) {
        int inv = invFind(s.self, "crossbow");
        if (inv >= 0) {
          invSlot_ = inv; invHot_ = s.self.hotbarIndex;
          swapToHotbar(g, inv, s.self.hotbarIndex);
          done_ = true;
        }
      }
      return;
    }

    if (fired_) { // restore the pre-module slot shortly after the shot
      if (nowMs() >= backAt_) {
        if (prevSlot_ >= 0) invq::release(g, s.self);
        else if (invSlot_ >= 0) g.clickSlot(invSlot_, invHot_, "SWAP");
        reset();
        client().setModuleEnabled(&m, false); // one-shot: the next bind press arms it again
      }
      return;
    }

    // watched the charge: using -> not using means the crossbow fired.
    if (holdingLike(s.self, "crossbow")) {
      if (wasUsing_ && !s.self.usingItem) { fired_ = true; backAt_ = nowMs() + 100; }
      wasUsing_ = s.self.usingItem;
    } else if (wasUsing_) { // the user moved it away before firing: restore now
      wasUsing_ = false;
      if (prevSlot_ >= 0) invq::release(g, s.self);
      else if (invSlot_ >= 0) g.clickSlot(invSlot_, invHot_, "SWAP");
      reset();
      client().setModuleEnabled(&m, false);
    }
  }
};
REGISTER_BEHAVIOR(InstantCrossbowB, "instant-crossbow");
} // namespace

// ==================================================================== Instant Shield
namespace {
struct InstantShieldB : Behavior {
  bool out_ = false;
  int prevSlot_ = -1;              // hotbar restore
  int invSlot_ = -1, invHot_ = -1;  // inventory SWAP pair
  KeyEdge key_;

  // frame() rather than tick(): a 20 Hz poll misses fast key taps.
  void frame(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load() || !s.inGame) return;
    int bind = m.kval("instant-shield-swap-key");
    if (!bind || !key_.pressed(bind)) return;

    if (!out_) {
      int slot = hotbarFind(s.self, "shield");
      if (slot >= 0) {
        prevSlot_ = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
        invq::hold(g, s.self, slot, 3600000, this); // held until the key swaps back
        out_ = true;
      } else if (m.bval("instant-shield-from-inventory")) {
        int inv = invFind(s.self, "shield");
        if (inv >= 0) {
          invSlot_ = inv; invHot_ = s.self.hotbarIndex;
          swapToHotbar(g, inv, s.self.hotbarIndex);
          out_ = true;
        }
      }
    } else { // swap back exactly the way we came
      if (prevSlot_ >= 0) invq::release(g, s.self);
      else if (invSlot_ >= 0) g.clickSlot(invSlot_, invHot_, "SWAP");
      prevSlot_ = -1; invSlot_ = -1; invHot_ = -1;
      out_ = false;
    }
  }
  void onDisable(Module& m) override {
    prevSlot_ = -1; invSlot_ = -1; invHot_ = -1; out_ = false; key_.prev = false;
    (void)m;
  }
};
REGISTER_BEHAVIOR(InstantShieldB, "instant-shield");
} // namespace

// ==================================================================== Keep Sprint
namespace {
struct KeepSprintB : Behavior {
  uint64_t lastAttack_ = 0;
  uint64_t repressAt_ = 0;
  bool waiting_ = false;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (combat().attackAtMs != lastAttack_) { // fresh attack
      lastAttack_ = combat().attackAtMs;
      if (s.self.sprinting && client().keyDown(keys::K_W)) {
        // momentary sprint drop on the hit: vanilla keeps sprint through a swing,
        // the reference drops it for the KB benefit and re-arms after randomized ticks
        // (a fixed +1-tick handoff is a fingerprint).
        g.setKey(keys::K_W, false);
        g.setSprint(false);
        float ticks = (float)rng().range(m.fval("keep-sprint-restore-delay-min"), m.fval("keep-sprint-restore-delay-max"));
        repressAt_ = nowMs() + (uint64_t)(ticks * 50.f + 0.5f);
        waiting_ = true;
      }
    }
    if (waiting_ && nowMs() >= repressAt_) {
      waiting_ = false;
      // keys_[] tracks the physical key, so keyDown stayed true across our
      // synthetic release — only re-press when the player is still holding W.
      if (client().keyDown(keys::K_W)) {
        g.setKey(keys::K_W, true);
        g.setSprint(true);
      }
    }
  }
  void onDisable(Module& m) override { waiting_ = false; lastAttack_ = 0; (void)m; }
};
REGISTER_BEHAVIOR(KeepSprintB, "keep-sprint");
} // namespace

// ==================================================================== Kill Aura
namespace {
struct KillAuraB : Behavior {
  uint64_t target_ = 0;
  uint64_t acquiredMs_ = 0;  // when target_ was picked (shared humanized reaction delay)
  uint64_t skipUntil_ = 0;   // miss-chance window: no packets at all
  Swapper axe_;              // on-shielding "Prefer Axe"
  uint64_t axeUntil_ = 0;
  Vec3 aimPoint_{};
  bool aimHave_ = false;

  void onDisable(Module& m) override { release(); (void)m; }
  void release() {
    if (Game* g = client().game()) axe_.back(*g, client().snap().self);
    target_ = 0; aimHave_ = false;
  }

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) { aimHave_ = false; return; }
    aimHave_ = false;

    if (m.bval("kill-aura-weapon-only") && !holdingWeaponX(s)) { release(); return; }
    float reach = m.fval("kill-aura-reach");

    // sticky targeting: keep the current one until it dies, stops being an
    // enemy, or slips out of reach (+0.5 hysteresis) — no crosshair flip-flop.
    const EntityInfo* t = byHandle(s, target_);
    if (t && (t->dead || !isEnemyOf(s, *t, false) || eyeToBox(s, *t) > reach + 0.5f)) t = nullptr;
    // Sticky Targeting off: pick fresh every tick (the reaction delay only
    // restarts when the pick actually changes)
    uint64_t prevTarget = target_;
    bool sticky = m.bval("kill-aura-sticky-targeting");
    if (!sticky) t = nullptr;
    if (!t) {
      bool playersOnly = m.bval("kill-aura-player-only");
      float fov = m.fval("kill-aura-target-fov");
      // consensus first: fight whoever the other combat modules are already on
      // (the reference TargetManager), else our own pick
      const EntityInfo* p = tgt::primary(s);
      if (p && (!playersOnly || p->kind == EntKind::Player) && eyeToBox(s, *p) <= reach &&
          (fov >= 360.f || s.camera().angleTo(p->pos) <= fov * 0.5f)) t = p;
      else t = bestTarget(s, playersOnly ? "Players" : "", reach, fov >= 360.f ? 360.f : fov * 0.5f, true, 0); // fov = whole cone
      target_ = t ? t->handle : 0;
      if (target_ != prevTarget || sticky) acquiredMs_ = target_ != prevTarget ? nowMs() : acquiredMs_;
    }
    if (!t) { release(); return; }
    tgt::registerTarget(t->handle);

    // on-shielding handling against the raised shield.
    bool shielding = atk::shieldUp(*t);
    std::string onShield = m.enumVal("kill-aura-on-shielding");
    if (shielding && onShield == "Skip") { release(); return; }
    if (shielding && onShield == "Prefer Axe") {
      // re-asserted each tick: the shared hold stays alive while shielding does
      if (axe_.swapTo(g, s.self, "_axe", 1000)) axeUntil_ = nowMs() + 250; // hold the axe briefly
    }
    if (axe_.prevSlot >= 0 && (!shielding || nowMs() > axeUntil_)) { axe_.back(g, s.self); axeUntil_ = 0; }

    // miss chance: roll each fireable tick; a "missed" swing sends nothing.
    float miss = m.fval("kill-aura-miss-chance");
    if (miss > 0.f && rng().next01() * 100.f < miss) { skipUntil_ = nowMs() + 100; return; }
    if (nowMs() < skipUntil_) return;

    // aim: enabled anatomy bands, closest-to-eye band wins.
    static const AimBand kb[6] = {{0.85f, 1.f}, {0.78f, 0.85f}, {0.55f, 0.78f}, {0.45f, 0.55f}, {0.25f, 0.45f}, {0.05f, 0.25f}};
    bool use[6] = { m.bval("kill-aura-aim-points-head"), m.bval("kill-aura-aim-points-neck"), m.bval("kill-aura-aim-points-chest"),
                   m.bval("kill-aura-aim-points-waist"), m.bval("kill-aura-aim-points-thighs"), m.bval("kill-aura-aim-points-legs") };
    Vec3 p = anatomyAim(s, *t, kb, use, 6);
    float yaw, pitch;
    anglesTo(s.self.eye, p, yaw, pitch);

    // humanized aim: distance-scaled jitter (tight when close, loose when far).
    if (m.bval("kill-aura-humanized-aim")) {
      float j = std::min(3.f, 3.f / std::max(1.f, s.self.eye.distTo(p)));
      yaw += (float)rng().range(-j, j);
      pitch += (float)rng().range(-j, j);
    }

    // rotation caps (yaw from current view; pitch is naturally bounded).
    float dYaw = wrapDegrees(yaw - s.self.yaw);
    float maxYaw = m.fval("kill-aura-max-yaw");
    if (std::abs(dYaw) > maxYaw) yaw = s.self.yaw + (dYaw > 0 ? maxYaw : -maxYaw);
    pitch = std::max(-89.9f, std::min(89.9f, pitch));
    aimPoint_ = p; aimHave_ = true;

    // cooldown gate: attack only past the threshold charge.
    if (attackCharge(s.self, lastSwingMs()) < rollThreshold(m) / 100.f) return;

    // criticals interplay (their module, our swing).
    if (Module* crit = client().mm().byId("criticals")) {
      if (crit->enabled.load()) {
        std::string cm = crit->enumVal("criticals-mode");
        if (cm != "Silent") { // Silent: hit immediately (packet-level crits unavailable here)
          if (s.self.onGround) { // start the crit hop, hit on the way down
            g.jump();
            if (cm == "Minimal") g.scaleVelocity(1.f, 0.45f, 1.f);
            return;
          }
          if (s.self.velocity.y > -0.05f) return; // rising/at apex: wait for the fall
        }
      }
    }

    if (!atk::reactionElapsed(acquiredMs_)) return; // humanized pause on a fresh target
    // fire: silent rotation — the attack packet carries the aim, the camera stays.
    if (!atk::mayAttack()) return; // shared swing gate: retry next tick
    float sy = s.self.yaw, sp = s.self.pitch;
    rot::snap(yaw, pitch);
    g.attack(t->handle);
    registerAttack(t->handle);
    rot::snap(sy, sp);
  }

  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("kill-aura-render-dot") || !aimHave_) return;
    drawAimDot(m, s, dl, aimPoint_, "kill-aura-dot-size", "kill-aura-dot-color");
  }
};
REGISTER_BEHAVIOR(KillAuraB, "kill-aura");
} // namespace

// ==================================================================== No Miss Delay
namespace {
struct NoMissDelayB : Behavior {
  uint64_t vanillaUntil_ = 0;
  void onMouseButton(Module& m, int button, bool down, const GameSnapshot& s) override {
    if (!m.enabled.load() || !down || button != 0 || !s.inGame) return;
    Game* g = client().game();
    if (!g) return;
    if (g->crosshairEntity() != 0) return; // the click hit: no miss penalty applies
    // humanize: sometimes let vanilla keep the miss cooldown.
    if (rng().next01() * 100.f < m.fval("no-miss-delay-humanize")) vanillaUntil_ = nowMs() + 600;
  }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    // attack speed 16 = the 1.9 miss-swing recovery no longer gates the next hit
    // (the closest native expression of the reference's cooldown-reset skip).
    Module* o = client().mm().byId("options");
    bool noHitDelay = o && o->enabled.load() && o->bval("options-no-hit-delay");
    if (m.bval("no-miss-delay-in-combat-only")) {
      bool inCombat = bestTarget(s, "Players", m.fval("no-miss-delay-range"), 180.f, false) != nullptr;
      if (!inCombat) { g.setAttackSpeed(4.f); return; } // out of combat: fully vanilla
    }
    bool vanilla = nowMs() < vanillaUntil_ && !noHitDelay; // options' own setting dominates
    g.setAttackSpeed(vanilla ? 4.f : 16.f);
  }
  void onDisable(Module& m) override {
    if (Game* g = client().game()) g->setAttackSpeed(4.f);
    vanillaUntil_ = 0;
    (void)m;
  }
};
REGISTER_BEHAVIOR(NoMissDelayB, "no-miss-delay");
} // namespace

// ==================================================================== Predict Double Hand
namespace {
struct PredictDoubleHandB : Behavior {
  bool out_ = false;              // totem currently mainhanded
  int prevSlot_ = -1;             // hotbar restore
  int invSlot_ = -1, invHot_ = -1; // inventory SWAP pair
  uint64_t restoreAt_ = 0;

  void onEnable(Module& m) override { out_ = false; prevSlot_ = -1; invSlot_ = -1; invHot_ = -1; restoreAt_ = 0; (void)m; }

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;

    // pause while these own the mainhand.
    if (m.bval("predict-double-hand-pause-auto-crystal") && client().mm().isModuleEnabled("auto-crystal")) return;
    if (m.bval("predict-double-hand-pause-auto-hit-crystal") && client().mm().isModuleEnabled("auto-hit-crystal")) return;
    if (m.bval("predict-double-hand-pause-shield") && client().mm().isModuleEnabled("auto-shield")) return;

    float sens = m.fval("predict-double-hand-sensitivity");
    bool threat = false;
    if (m.bval("predict-double-hand-triggers-anchors")) threat |= anchorThreat(g, s);
    if (m.bval("predict-double-hand-triggers-obsidian")) threat |= obbyThreat(g, s);
    if (m.bval("predict-double-hand-triggers-crystals")) threat |= crystalThreat(s, 6.f * sens);
    if (m.bval("predict-double-hand-triggers-sword-pop")) threat |= s.self.health <= 8.f * sens;
    if (m.bval("predict-double-hand-triggers-mace")) threat |= maceThreat(s);
    if (m.bval("predict-double-hand-triggers-pearl")) threat |= pearlThreat(s, 8.f * sens);

    if (threat) {
      restoreAt_ = 0; // a fresh threat cancels any pending restore
      if (!out_) {
        int slot = hotbarFind(s.self, "totem");
        if (slot >= 0) {
          prevSlot_ = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
          invq::hold(g, s.self, slot, 3600000, this); // held until the threat clears
          out_ = true;
        } else {
          int inv = invFind(s.self, "totem");
          if (inv >= 0) {
            invSlot_ = inv; invHot_ = s.self.hotbarIndex;
            swapToHotbar(g, inv, s.self.hotbarIndex);
            out_ = true;
          }
        }
      }
    } else if (out_) {
      // threat clear: swap back after the randomized re-swap delay.
      if (!restoreAt_) restoreAt_ = nowMs() + rangeMs(m, "predict-double-hand-re-swap-delay");
      else if (nowMs() >= restoreAt_) {
        if (prevSlot_ >= 0) invq::release(g, s.self);
        else if (invSlot_ >= 0) g.clickSlot(invSlot_, invHot_, "SWAP");
        prevSlot_ = -1; invSlot_ = -1; invHot_ = -1;
        out_ = false; restoreAt_ = 0;
      }
    }
  }
  void onDisable(Module& m) override {
    out_ = false; prevSlot_ = -1; invSlot_ = -1; invHot_ = -1; restoreAt_ = 0;
    (void)m;
  }
};
REGISTER_BEHAVIOR(PredictDoubleHandB, "predict-double-hand");
} // namespace

// ==================================================================== Silent Aim
namespace {
struct SilentAimB : Behavior {
  Vec3 aimPoint_{};
  bool aimHave_ = false;

  // Closest angular candidate within the yaw/pitch caps and reach.
  const EntityInfo* pick(Module& m, const GameSnapshot& s, Vec3& pOut) {
    bool playersOnly = m.bval("silent-aim-player-only");
    float maxYaw = m.fval("silent-aim-max-yaw");
    float maxPitch = m.fval("silent-aim-max-pitch");
    static const AimBand bands[7] = {{0.85f, 1.f}, {0.78f, 0.85f}, {0.35f, 0.78f}, {0.55f, 0.7f}, {0.25f, 0.45f}, {0.1f, 0.25f}, {0.f, 0.1f}};
    bool use[7] = { m.bval("silent-aim-aim-points-head"), m.bval("silent-aim-aim-points-neck"), m.bval("silent-aim-aim-points-body"),
                   m.bval("silent-aim-aim-points-arms"), m.bval("silent-aim-aim-points-thighs"), m.bval("silent-aim-aim-points-legs"),
                   m.bval("silent-aim-aim-points-feet") };
    const EntityInfo* best = nullptr;
    float bestOff = 1e9f;
    for (auto& e : s.entities) {
      if (e.dead || !isEnemyOf(s, e, false)) continue;
      if (playersOnly && e.kind != EntKind::Player) continue;
      if (eyeToBox(s, e) > reachLimit()) continue;
      Vec3 p = anatomyAim(s, e, bands, use, 7);
      float yaw, pitch;
      anglesTo(s.self.eye, p, yaw, pitch);
      float dYaw = std::abs(wrapDegrees(yaw - s.self.yaw));
      float dPitch = std::abs(pitch - s.self.pitch);
      if (dYaw > maxYaw || dPitch > maxPitch) continue;
      float off = dYaw + dPitch;
      if (off < bestOff) { bestOff = off; best = &e; pOut = p; }
    }
    return best;
  }

  void onMouseButton(Module& m, int button, bool down, const GameSnapshot& s) override {
    if (!m.enabled.load() || !down || button != 0 || !s.inGame) return;
    Game* g = client().game();
    if (!g) return;
    if (g->crosshairEntity() != 0) return; // the vanilla hit already landed on target
    if (m.bval("silent-aim-weapon-only") && !holdingWeaponX(s)) return;
    Vec3 p;
    const EntityInfo* t = pick(m, s, p);
    if (!t) return;
    float yaw, pitch;
    anglesTo(s.self.eye, p, yaw, pitch);
    pitch = std::max(-89.9f, std::min(89.9f, pitch));
    // silent: aim lives only in the attack packet, the camera never moves.
    if (!atk::mayAttack(50)) return; // shared swing gate: another module swung this tick
    float sy = s.self.yaw, sp = s.self.pitch;
    rot::snap(yaw, pitch);
    g->attack(t->handle);
    registerAttack(t->handle);
    rot::snap(sy, sp);
    aimPoint_ = p; aimHave_ = true;
  }

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) { aimHave_ = false; return; }
    if (!s.inGame || client().gameplayPaused()) { aimHave_ = false; return; }
    if (!m.bval("silent-aim-continuous-tracking")) return; // keep the last fired dot
    Vec3 p;
    const EntityInfo* t = pick(m, s, p);
    if (t) { aimPoint_ = p; aimHave_ = true; }
    else aimHave_ = false;
    (void)g;
  }

  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("silent-aim-render-dot") || !aimHave_) return;
    drawAimDot(m, s, dl, aimPoint_, "silent-aim-dot-size", "silent-aim-dot-color");
  }
};
REGISTER_BEHAVIOR(SilentAimB, "silent-aim");
} // namespace

// ==================================================================== Swap Hit
namespace {
struct SwapHitB : Behavior {
  bool pending_ = false, swapped_ = false;
  uint64_t hitAt_ = 0, backAt_ = 0;
  int prevSlot_ = -1;
  uint64_t target_ = 0;

  void onMouseButton(Module& m, int button, bool down, const GameSnapshot& s) override {
    if (!m.enabled.load() || !down || button != 0 || !s.inGame) return;
    Game* g = client().game();
    if (!g) return;
    if (m.bval("swap-hit-totem-only") && !holdingLike(s.self, "totem")) return;
    uint64_t ch = g->crosshairEntity();
    const EntityInfo* t = ch ? byHandle(s, ch) : nullptr;
    if (!t || !isEnemyOf(s, *t, false)) return;
    // shield-aware: swords do nothing into a block unless we prefer the axe.
    bool preferAxe = m.bval("swap-hit-prefer-axe");
    bool shield = m.bval("swap-hit-shield-aware") && atk::shieldUp(*t);
    if (shield && !preferAxe) return;
    const char* frag = shield ? "_axe" : "sword";
    int slot = hotbarFind(s.self, frag);
    if (slot < 0) return;

    // our WndProc runs before the game: swallow the click, swap now, and issue
    // the hit ourselves after the configured delay.
    prevSlot_ = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
    invq::hold(*g, s.self, slot, 3600000, this); // held until the swap-back delay restores it
    target_ = t->handle;
    pending_ = true;
    hitAt_ = nowMs() + (uint64_t)m.fval("swap-hit-swap-delay");
    client().swallowClick();
  }

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame) return;
    if (pending_ && nowMs() >= hitAt_ && atk::mayAttack(50)) { // gate busy: stay pending
      pending_ = false;
      // a click that slipped past the swallow (no input hook yet): if the game already landed this
      // hit for us, don't double-swing.
      bool already = combat().attackAtMs && combat().attackAtMs + 120 > nowMs() && combat().attackHandle == target_;
      const EntityInfo* t = byHandle(s, target_);
      if (!already && t && !t->dead) {
        g.attack(t->handle);
        registerAttack(t->handle);
      }
      swapped_ = prevSlot_ >= 0;
      backAt_ = nowMs() + (uint64_t)m.fval("swap-hit-swap-back-delay");
    }
    if (swapped_ && nowMs() >= backAt_) {
      if (prevSlot_ >= 0) invq::release(g, s.self);
      prevSlot_ = -1;
      swapped_ = false;
    }
  }
  void onDisable(Module& m) override {
    pending_ = false; swapped_ = false; prevSlot_ = -1; target_ = 0;
    (void)m;
  }
};
REGISTER_BEHAVIOR(SwapHitB, "swap-hit");
} // namespace

// ==================================================================== Totem Hit
namespace {
struct TotemHitB : Behavior {
  uint64_t lastAttack_ = 0;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (combat().attackAtMs != lastAttack_) {
      lastAttack_ = combat().attackAtMs;
      const EntityInfo* t = byHandle(s, combat().attackHandle);
      // the target's totem state isn't in the snapshot; the reference applies the
      // sprint-KB boost on player hits, which is the observable half of a
      // totem pop — close enough for single-player.
      if (t && t->kind == EntKind::Player) g.setSprint(true);
    }
  }
  void onDisable(Module& m) override { lastAttack_ = 0; (void)m; }
};
REGISTER_BEHAVIOR(TotemHitB, "totem-hit");
} // namespace

} // namespace grinch::bh::pfx
