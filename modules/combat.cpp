// GRINCH combat behaviors (10 modules): auto-clicker, triggerbot, reach, backtrack,
// sprint-reset, aim-assist, hit-select, velocity, lag-range, misplace.
#include "modules/helpers.h"
#include "modules/managers.h"
#include "modules/port_helpers.h" // firstSolidOnSegment (auto clicker Stop On Block)
#include <cmath>

namespace grinch::bh {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

// ================================================================ Auto Clicker
namespace {
struct AutoClickerB : Behavior {
  uint64_t nextUs_ = 0;
  bool firstHit_ = false;
  bool flip_ = false;
  uint64_t lastTarget_ = 0;
  // reference Ghost / Interval state
  uint64_t lastClickMs_ = 0;
  float clickGapMs_ = 200.f;      // 1000 / random CPS in [Min, Max], re-rolled per click
  float reactBase_ = 0.f;         // per-session reaction mean: gauss(Reaction Time) within +-50
  float reactSetting_ = -1.f;     // Reaction Time it was rolled for
  uint64_t ghostTarget_ = 0, ghostSeenMs_ = 0;
  float ghostReact_ = 0.f;        // this target's reaction delay

  static float gaussf(float mean, float sd) { return (float)gauss(rng(), mean, sd); }
  void rollGap(const Module& m) {
    float lo = std::max(m.fval("auto-clicker-min-cps"), 1.f), hi = std::max(lo, m.fval("auto-clicker-max-cps"));
    clickGapMs_ = 1000.f / (float)rng().range(lo, hi);
  }
  float rollReact(const Module& m) {
    float rt = m.fval("auto-clicker-reaction-time");
    if (rt != reactSetting_) { // re-roll the session mean when the setting moves
      reactSetting_ = rt;
      reactBase_ = rt <= 0.f ? 0.f : std::max(rt - 50.f, std::min(rt + 50.f, gaussf(rt, 25.f)));
    }
    if (reactBase_ <= 0.f) return 0.f;
    float j = m.fval("auto-clicker-reaction-jitter") > 0.f ? m.fval("auto-clicker-reaction-jitter") : 1.f;
    return std::max(0.f, std::min(reactBase_ + 3.f * j, gaussf(reactBase_, j)));
  }
  // a block (not an entity) under the crosshair within block reach
  static bool lookingAtBlock(Game& game, const GameSnapshot& s) {
    if (game.crosshairEntity()) return false;
    Vec3 end = s.self.eye + mcLookDir(s.self.yaw, s.self.pitch) * 4.5f;
    Vec3 hit;
    return pfx::firstSolidOnSegment(game, s.self.eye, end, hit);
  }
  void click(Game& game, const GameSnapshot& snap, bool right) {
    lastClickMs_ = nowMs();
    if (right) { game.useItem(); return; }
    uint64_t t = game.crosshairEntity();
    const EntityInfo* te = t ? byHandle(snap, t) : nullptr;
    bool ok = te && !te->dead && (te->kind != EntKind::Player || isEnemyOf(snap, *te, false)) &&
              distTo(snap, *te) <= reachLimit() + 0.3f;
    if (ok && atk::mayAttack(50)) atk::moduleHit(game, snap, t);
    else if (!t) game.leftClick();
  }
  // Reference AutoClicker: Interval = a fixed-rate click of the chosen button;
  // Ghost = humanized left clicks (CPS range + per-target reaction delay) that
  // run on their own, without holding the mouse.
  void referenceFrame(Module& m, Game& game, const GameSnapshot& snap, bool interval) {
    if (snap.onScreen) return;
    uint64_t now = nowMs();
    if (interval) {
      if ((float)(now - lastClickMs_) >= m.fval("auto-clicker-interval"))
        click(game, snap, m.enumVal("auto-clicker-click") == "Right");
      return;
    }
    if (snap.self.usingItem) return;
    if (m.bval("auto-clicker-stop-on-block") && lookingAtBlock(game, snap)) return;
    if (m.bval("auto-clicker-weapons-only") &&
        !(contains(snap.self.heldName, "sword") || contains(snap.self.heldName, "_axe"))) return;
    uint64_t t = game.crosshairEntity();
    if (t) {
      if (t != ghostTarget_) { ghostTarget_ = t; ghostSeenMs_ = now; ghostReact_ = rollReact(m); }
      if ((float)(now - ghostSeenMs_) < ghostReact_) return;
    } else {
      ghostTarget_ = 0;
    }
    if ((float)(now - lastClickMs_) >= clickGapMs_) {
      click(game, snap, false);
      rollGap(m);
    }
  }
  void onEnable(Module& m) override { ghostTarget_ = 0; reactSetting_ = -1.f; rollGap(m); }

  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { firstHit_ = false; return; }
    if (!snap.inGame || client().gameplayPaused()) return;
    std::string refMode = m.enumVal("auto-clicker-mode");
    if (refMode == "Ghost" || refMode == "Interval") { referenceFrame(m, game, snap, refMode == "Interval"); return; }
    bool invOk = !snap.onScreen || (m.bval("auto-clicker-inventory") && client().keyDown(keys::K_LEFT_SHIFT));
    if (!invOk) return;
    if (m.bval("auto-clicker-weapons-only") && !holdingWeaponX(snap)) return;
    bool holding = client().mouseDown(0);
    if (!holding) { firstHit_ = false; return; }
    if (m.bval("auto-clicker-block-break") && game.destroyStage() >= 0) return; // pause while mining
    // the reference: never click while using an item (block-hit mode manages its own shield)
    if (m.enumVal("auto-clicker-block-hit-mode") == "Disabled" && snap.self.usingItem) return;
    if (m.bval("auto-clicker-delay-first-hit") && !firstHit_) {
      if (snap.self.hurtTime == 0) return; // wait to get hit before starting ("hit selecting")
      firstHit_ = true;
    }
    uint64_t now = nowUs();
    // the reference: a fresh target under the crosshair gets a gaussian "reaction time" before
    // the first click: clamp(gauss(200,30) * gauss(1,0.3), 80, 500) ms
    if (game.crosshairEntity() != lastTarget_) {
      lastTarget_ = game.crosshairEntity();
      double react = gauss(rng(), 200.0, 30.0) * gauss(rng(), 1.0, 0.3);
      react = std::max(80.0, std::min(500.0, react));
      uint64_t at = now + (uint64_t)(react * 1000.0);
      if (at > nextUs_) nextUs_ = at;
    }
    if (now < nextUs_) return;

    float cps = m.fval("auto-clicker-cps");
    std::string mode = m.enumVal("auto-clicker-mode");
    if (mode == "Legit") cps = std::max(1.f, cps + (float)gauss(rng(), 0.0, 1.0) * 1.3f);
    else if (mode == "Adaptive") cps = std::max(1.f, cps + std::min(6.f, (float)combat().comboHits * 1.4f));
    else cps = std::max(1.f, cps + (float)gauss(rng(), 0.0, 1.0) * 0.6f); // the reference: every click re-samples the interval
    // easy refill: inside the inventory (shift-click refills) click as fast as allowed
    if (snap.onScreen && m.bval("auto-clicker-easy-refill")) cps = std::max(cps, 20.f);
    if (m.bval("auto-clicker-butterfly")) { // alternating fast/slow drops
      cps *= flip_ ? 1.18f : 0.84f;
      flip_ = !flip_;
    }
    uint64_t interval = (uint64_t)(1000000.0 / std::max(1.f, cps));

    uint64_t t = game.crosshairEntity();
    bool fakeSwing = false;
    const EntityInfo* te = t ? byHandle(snap, t) : nullptr;
    bool validTarget = te && targetMatch(*te, "Players") && isEnemyOf(snap, *te, false) &&
                      distTo(snap, *te) <= reachLimit() + 0.3f;
    // shared swing gate (one tick): another module just swung -> click next frame
    if (t && validTarget && !atk::mayAttack(50)) return;
    if (t && validTarget && hitSelectAllows(snap, t, &fakeSwing)) {
      if (!atk::moduleHit(game, snap, t)) return;
      // block-hit: raise the shield right after the swing (1.8 style)
      std::string bhm = m.enumVal("auto-clicker-block-hit-mode");
      bool hasShield = contains(snap.self.offhand.itemName, "shield") || contains(snap.self.heldName, "shield");
      if (bhm != "Disabled" && hasShield &&
          (!m.bval("auto-clicker-block-require-hold") || client().mouseDown(1)) &&
          (bhm == "Normal" || (te && te->hurtTime >= 8)))
        game.useItem();
    } else if (!snap.onScreen && (!(t && validTarget) || fakeSwing)) { // no real click swings behind a screen
      game.leftClick(); // at air or a block, or a hit-select fake swing
    }
    nextUs_ = now + interval;
  }
};
REGISTER_BEHAVIOR(AutoClickerB, "auto-clicker");
} // namespace

// ================================================================ Triggerbot
namespace {
// Reference Triggerbot (per game tick): a randomized reaction Delay after the
// crosshair finds a target, the Targets / Sword / Crystal rule sets, the
// attack-cooldown window (Weapon Only) or a millisecond Custom Cooldown, TPS
// Sync, shield skip, Sticky Target, and a per-acquisition Miss Chance.
struct TriggerbotB : Behavior {
  uint64_t seenHandle_ = 0;   // current acquisition (reference: s)
  bool missed_ = false;       // Miss Chance rolled a miss for this acquisition (reference: t)
  uint64_t sticky_ = 0;       // Sticky Target lock (reference: r)
  uint64_t delayStart_ = 0, delayMs_ = 0;   // reaction Delay window (reference: p / k)
  uint64_t customStart_ = 0, customMs_ = 0; // Custom Cooldown window (reference: q / o)
  float cooldownRoll_ = -1.f;               // Cooldown % rolled per attack (reference: l)
  std::unordered_map<uint64_t, uint64_t> debugAt_;

  static bool valuable(const std::string& n) { // reference InventoryUtil3.b
    static const char* k[] = { "diamond_helmet", "diamond_chestplate", "diamond_leggings", "diamond_boots",
      "netherite_helmet", "netherite_chestplate", "netherite_leggings", "netherite_boots", "diamond_pickaxe",
      "netherite_pickaxe", "diamond_sword", "netherite_sword", "diamond_axe", "netherite_axe", "totem_of_undying",
      "golden_apple", "ender_pearl", "experience_bottle", "end_crystal", "respawn_anchor", "glowstone" };
    for (const char* v : k) if (contains(n, v)) return true;
    return false;
  }
  static bool lootNear(const GameSnapshot& s, const Vec3& at) { // reference InventoryUtil3.a: > 3 valuables
    int n = 0;
    for (auto& it : s.items)
      if (it.pos.y >= std::floor(at.y) && it.pos.distTo(at) <= 15.f && valuable(lower(it.name + " " + it.typeName))) n++;
    return n > 3;
  }
  void rerollDelay(const Module& m) {
    delayStart_ = nowMs();
    float lo = m.fval("triggerbot-delay-min"), hi = std::max(lo, m.fval("triggerbot-delay-max"));
    delayMs_ = (uint64_t)rng().range(lo, hi);
  }
  void rerollCustom(const Module& m) {
    customStart_ = nowMs();
    float lo = m.fval("triggerbot-custom-cooldown-min"), hi = std::max(lo, m.fval("triggerbot-custom-cooldown-max"));
    customMs_ = (uint64_t)rng().range(lo, hi);
  }
  void lose() { seenHandle_ = 0; missed_ = false; }
  void debug(const Module& m, const EntityInfo& e, const char* why) {
    if (!m.bval("triggerbot-debug-targets")) return;
    uint64_t now = nowMs();
    uint64_t& last = debugAt_[e.handle];
    if (now - last < 3000) return; // reference: rate-limited per entity
    last = now;
    client().notify("Triggerbot skipped " + e.name + ": " + why, 0xFFE5A50Au, 3.f);
  }

  void onEnable(Module& m) override { sticky_ = 0; lose(); rerollDelay(m); rerollCustom(m); cooldownRoll_ = -1.f; }
  void onDisable(Module&) override { sticky_ = 0; lose(); }

  void tick(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) { sticky_ = 0; lose(); return; }
    // Sticky Target: released when it dies or leaves Sticky Range
    if (sticky_) {
      const EntityInfo* st = byHandle(snap, sticky_);
      if (!st || st->dead || distTo(snap, *st) > m.fval("triggerbot-sticky-range")) sticky_ = 0;
    }
    if (client().gameplayPaused()) return;
    if (m.bval("triggerbot-pause-in-screen") && snap.onScreen) return;
    if (snap.self.usingItem) return; // reference: never while eating / blocking
    if (m.bval("triggerbot-require-left-click") && !client().mouseDown(0)) { lose(); return; }
    // GRINCH extra; meaningless with Require Left Click (it would never fire)
    if (m.bval("triggerbot-ignore-while-clicking") && !m.bval("triggerbot-require-left-click") && client().mouseDown(0)) return;

    uint64_t t = game.crosshairEntity();
    const EntityInfo* e = t ? byHandle(snap, t) : nullptr;
    if (!e) { lose(); rerollDelay(m); return; } // reference: the Delay restarts once the crosshair is empty
    if (t != seenHandle_) { seenHandle_ = t; missed_ = false; }
    bool blatant = m.enumVal("triggerbot-mode") == "Blatant";
    if (!blatant && nowMs() - delayStart_ < delayMs_) return;

    // ---- target validity (reference a_boolean_): friends, invisibles, Targets
    bool isPlayer = e->kind == EntKind::Player, isCrystal = e->kind == EntKind::Crystal;
    if (e->dead) { lose(); return; }
    if (isPlayer && e->friend_ && m.bval("triggerbot-ignore-friends")) { lose(); debug(m, *e, "friend"); return; }
    if (e->invisible && !m.bval("triggerbot-sword-settings-attack-invisibles")) { lose(); debug(m, *e, "invisible"); return; }
    bool any = m.bval("triggerbot-targets-any");
    bool okType = any || (m.bval("triggerbot-targets-players") && isPlayer && isEnemyOf(snap, *e, false)) ||
                  (m.bval("triggerbot-targets-crystals") && isCrystal);
    if (!okType) { lose(); debug(m, *e, isPlayer ? "not a valid player target (anti-bot / teams)" : "not in Targets"); return; }

    const std::string& held = snap.self.heldName;
    bool weapon = contains(held, "sword") || contains(held, "_axe") || contains(held, "mace");
    bool axe = contains(held, "_axe");
    // Weapon Only binds players (and every non-crystal when Targets: Any)
    bool weaponBound = isPlayer || (any && !isCrystal);
    if (weaponBound && m.bval("triggerbot-sword-settings-weapon-only") && !weapon) { debug(m, *e, "Weapon Only: hold a sword / axe / mace"); return; }
    if (isCrystal && m.bval("triggerbot-crystal-settings-crystal-only") && !contains(held, "end_crystal")) { debug(m, *e, "Crystal Only: hold a crystal"); return; }
    float reach = reachLimit();
    Module* er = client().mm().byId("extended-reach"); // Works With Triggerbot: fire on its 4-block hits
    if (er && er->enabled.load() && er->bval("extended-reach-works-with-triggerbot")) reach = std::max(reach, 4.f);
    if (distTo(snap, *e) > reach + 0.3f) { debug(m, *e, "out of reach"); return; }

    // ---- cooldown: the attack-strength window (Weapon Only), else Custom Cooldown ms
    if (!isCrystal) {
      if (m.bval("triggerbot-sword-settings-weapon-only")) {
        if (cooldownRoll_ < 0.f) {
          float lo = m.fval("triggerbot-cooldown-min"), hi = std::max(lo, m.fval("triggerbot-cooldown-max"));
          cooldownRoll_ = (float)rng().range(lo, hi) / 100.f;
        }
        float need = cooldownRoll_;
        if (m.bval("triggerbot-tps-sync")) { // laggy server: wait for a fuller charge
          float tps = std::max(10.f, std::min(20.f, 1000.f / std::max(1.f, snap.serverMspt)));
          need = need + (1.f - need) * ((20.f - tps) / 10.f);
        }
        if (blatant) need = std::min(need, 0.5f);
        if (snap.self.attackStrength < need) return; // charging (normal, not reported)
      } else if (nowMs() - customStart_ < customMs_) {
        return;
      }
    }
    if (isCrystal && m.bval("triggerbot-crystal-settings-on-ground-only") && !snap.self.onGround) return;
    // a raised shield: hit it anyway (the Shield Breakers take it from there) unless
    // Skip Shielding is on, which waits for an axe. Shield Breaker 3 brings its own.
    if (m.bval("triggerbot-skip-shielding") && isPlayer && atk::shieldUp(*e) && !axe && !atk::shieldBreakerArmed(snap)) {
      debug(m, *e, "Skip Shielding: shield up (an axe goes through)");
      return;
    }
    // crit rules (players, holding a weapon)
    bool falling = !snap.self.onGround && snap.self.fallDistance > 0.f && snap.self.velocity.y < 0.f;
    if (isPlayer && weapon && m.bval("triggerbot-sword-settings-criticals-timing") && !snap.self.onGround && !falling) return;
    if (isPlayer && weapon && m.bval("triggerbot-sword-settings-crit-only") && !falling) { debug(m, *e, "Crit Only: hit while falling"); return; }
    if (m.bval("triggerbot-require-fall") && !falling) return;                       // GRINCH extra
    if (m.bval("triggerbot-auto-crit") && snap.self.onGround) { game.jump(); return; } // GRINCH extra
    if (isCrystal && m.bval("triggerbot-crystal-settings-pause-on-kill") && lootNear(snap, e->pos)) return;
    // Sticky Target: the first player locks
    if (m.bval("triggerbot-sticky-target") && isPlayer) {
      if (!sticky_) sticky_ = t;
      else if (sticky_ != t) { debug(m, *e, "Sticky Target: locked on someone else"); return; }
    }
    // Miss Chance: once per acquisition; a missed target is never retried
    if (isPlayer && !blatant) {
      float miss = m.fval("triggerbot-miss-chance");
      if (miss <= 0.f) missed_ = false;
      else {
        if (missed_) return;
        if (rng().next01() * 100.0 < miss) { missed_ = true; rerollDelay(m); return; }
      }
    }
    bool fakeSwing = false;
    if (!hitSelectAllows(snap, t, &fakeSwing)) { if (fakeSwing) game.leftClick(); debug(m, *e, "Hit Select is holding this hit"); return; }
    if (!atk::mayAttack(50)) return; // shared swing gate
    if (!atk::moduleHit(game, snap, t)) return;
    rerollDelay(m);
    rerollCustom(m);
    cooldownRoll_ = -1.f;
  }
};
REGISTER_BEHAVIOR(TriggerbotB, "triggerbot");
} // namespace

// ================================================================ Reach
namespace {
struct ReachB : Behavior {
  float applied_ = -1.f;
  uint64_t lastAttack_ = 0;
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    (void)snap;
    if (!m.enabled.load()) return;
    // the reference: re-roll the reach inside [min,max] after each of our attacks
    if (combat().attackAtMs != lastAttack_ && combat().attackAtMs > 0) {
      lastAttack_ = combat().attackAtMs;
      applied_ = -1.f;
    }
    if (applied_ < 0.f) {
      float lo = m.fval("reach-min-range"), hi = m.fval("reach-max-range");
      if (m.bval("reach-combo-mode")) { // after the combo cap, only the legit range
        float maxHits = m.fval("reach-max-hits");
        if (maxHits > 0.5f && (float)combat().comboHits >= maxHits) hi = lo;
      }
      if (hi < lo) hi = lo;
      applied_ = lo + (float)rng().next01() * (hi - lo);
      game.setReach(applied_);
      setReachCurrent(applied_); // attack gates read the live roll (reachLimit())
    }
  }
  void onDisable(Module&) override {
    if (Game* g = client().game()) g->setReach(3.f);
    applied_ = -1.f;
    lastAttack_ = 0;
    setReachCurrent(-1.f);
  }
};
REGISTER_BEHAVIOR(ReachB, "reach");
} // namespace

// ================================================================ Backtrack
namespace {
struct BacktrackB : Behavior {
  bool lagging_ = false;
  uint64_t lagStart_ = 0;
  float latency_ = -1.f; // rolled per lag session from the [Latency min, Latency max] window
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    // track positions for every player every frame (render state is computed in helpers)
    for (auto& e : snap.entities)
      if (e.kind == EntKind::Player && !e.dead) trackPosition(e.handle, e.pos);

    if (!m.enabled.load()) {
      if (lagging_) { game.holdFakeLag(false); lagging_ = false; }
      return;
    }
    if (!snap.inGame || snap.onScreen || client().gameplayPaused()) return;
    if (m.bval("backtrack-weapons-only") && !holdingWeaponX(snap)) return;
    if (m.bval("backtrack-require-click") && !client().mouseDown(0)) {
      if (lagging_) { game.holdFakeLag(false); lagging_ = false; }
      return;
    }
    // Only lag while an enemy is inside the [Range min, Range max] band
    const EntityInfo* t = bestTarget(snap, "Players", 12.f, 180.f, true);
    bool want = false;
    if (t) {
      float d = distTo(snap, *t);
      float rmin = std::max(m.fval("backtrack-min-range"), m.fval("backtrack-range-min"));
      float rmax = m.fval("backtrack-range-max");
      want = d >= rmin && d <= rmax;
    }
    if (want && !lagging_) {
      lagging_ = true;
      lagStart_ = nowMs();
      // roll this session's hold window (ms)
      float lo = m.fval("backtrack-latency-min"), hi = m.fval("backtrack-latency-max");
      latency_ = hi > lo ? (float)rng().range((double)lo, (double)hi) : -1.f;
      setFakeLagging(true);
    } else if (!want && lagging_) {
      lagging_ = false;
      setFakeLagging(false);
    }
    if (lagging_) game.holdFakeLag(true);
  }
  void onDisable(Module&) override {
    if (Game* g = client().game()) g->holdFakeLag(false);
    lagging_ = false;
    setFakeLagging(false);
  }
  // ghost box at the backtracked position while lagging
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load() || !lagging_) return;
    float delay = latency_ >= 0.f ? latency_ : m.fval("backtrack-delay");
    Module* r = client().mm().byId("reach");
    bool showReach = r && r->enabled.load() && r->bval("reach-show-backtrack");
    if (!showReach) return;
    for (auto& e : snap.entities) {
      if (e.kind != EntKind::Player || !isEnemyOf(snap, e, true)) continue;
      Vec3 p = backtrackedPos(e.handle, delay, e.pos);
      Box3 ghost{Vec3(p.x - e.size.x / 2, p.y, p.z - e.size.x / 2),
                 Vec3(p.x + e.size.x / 2, p.y + e.size.y, p.z + e.size.x / 2)};
      drawBox3D(dl, snap, ghost, 0x669510ACu, 1.f);
    }
  }
};
REGISTER_BEHAVIOR(BacktrackB, "backtrack");
} // namespace

// ================================================================ Sprint Reset
namespace {
struct SprintResetB : Behavior {
  uint64_t lastAttackSeen_ = 0;
  uint64_t resetAtMs_ = 0;
  uint64_t holdUntilMs_ = 0;
  bool active_ = false, didReset_ = false;
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { active_ = false; return; }
    if (!snap.inGame) return;
    if (combat().attackAtMs != lastAttackSeen_ && combat().attackAtMs > 0) {
      lastAttackSeen_ = combat().attackAtMs;
      if (m.bval("sprint-reset-weapons-only") && !holdingWeaponX(snap)) return;
      if (snap.self.hurtTime > 0 || combat().comboHits > 0) { // only reset on real hits
        // chance: roll each hit whether to tap at all
        if (rng().next01() * 100.0 > (double)m.fval("sprint-reset-chance")) return;
        // the reference KeepSprint: the reaction wait and release window are randomized, not fixed
        float react = (float)rng().range((double)m.fval("sprint-reset-reaction-min"),
                                         (double)m.fval("sprint-reset-reaction-max"));
        float delay = std::max(0.f, m.fval("sprint-reset-delay") + react);
        resetAtMs_ = nowMs() + (uint64_t)delay;
        float hmin = m.fval("sprint-reset-hold-length-min"), hmax = m.fval("sprint-reset-hold-length-max");
        double hold = rng().range(60.0, 130.0); // fallback window
        if (hmax > hmin) hold = rng().range((double)hmin, (double)hmax);
        holdUntilMs_ = resetAtMs_ + (uint64_t)hold;
        active_ = true;
        didReset_ = false;
      }
    }
    if (!active_) return;
    uint64_t now = nowMs();
    if (now < resetAtMs_) return;
    std::string mode = m.enumVal("sprint-reset-mode");
    if (!didReset_) {
      didReset_ = true;
      if (mode == "W-Tap") game.setKey(keys::K_W, false);
      else if (mode == "S-Tap") game.setKey(keys::K_S, true);
      else if (mode == "Sneak") game.setKey(keys::K_LEFT_SHIFT, true);
      else game.setSprint(false);
    }
    if (now >= holdUntilMs_) { // the reference: randomized release window
      if (mode == "W-Tap") game.setKey(keys::K_W, client().keyDown(keys::K_W));
      else if (mode == "S-Tap") game.setKey(keys::K_S, client().keyDown(keys::K_S));
      else if (mode == "Sneak") game.setKey(keys::K_LEFT_SHIFT, client().keyDown(keys::K_LEFT_SHIFT));
      else game.setSprint(true);
      active_ = false;
      didReset_ = false;
    }
  }
};
REGISTER_BEHAVIOR(SprintResetB, "sprint-reset");
} // namespace

// ================================================================ Aim Assist
namespace {
struct AimAssistB : Behavior {
  uint64_t lockedHandle_ = 0;
  uint64_t acquiredMs_ = 0; // when the current target was acquired (reaction delay)
  float lastYaw_ = 0, lastPitch_ = 0;
  bool haveLast_ = false;
  bool visible(Game& game, const Vec3& from, const Vec3& to) {
    for (int i = 1; i <= 4; i++) {
      Vec3 p = from + (to - from) * (i / 5.f);
      if (game.blockAt(p)) return false;
    }
    return true;
  }
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { lockedHandle_ = 0; haveLast_ = false; return; }
    if (!snap.inGame || snap.onScreen || client().gameplayPaused()) { haveLast_ = false; return; }
    // only-on-rotate: how much the view turned since last frame (own-vs-user is
    // approximate, but this is enough to stop locking a *still* view).
    float viewMoved = haveLast_
        ? std::abs(wrapDegrees(snap.self.yaw - lastYaw_)) + std::abs(snap.self.pitch - lastPitch_)
        : 999.f;
    lastYaw_ = snap.self.yaw; lastPitch_ = snap.self.pitch; haveLast_ = true;
    if (m.bval("aim-assist-weapons-only") && !holdingWeaponX(snap)) return;
    if (m.bval("aim-assist-crystal-only") && snap.self.heldName.find("end_crystal") == std::string::npos) return;
    if ((m.bval("aim-assist-require-click") || m.bval("aim-assist-require-left-click")) && !client().mouseDown(0)) {
      lockedHandle_ = 0;
      return;
    }
    if (m.bval("aim-assist-require-right-click") && !client().mouseDown(1)) { lockedHandle_ = 0; return; }
    if ((m.bval("aim-assist-check-block-break") || m.bval("aim-assist-stop-on-block-break")) && game.destroyStage() >= 0) return;

    // sticky targeting keeps the current target; lock-target only while attacking
    uint64_t prefer = ((m.bval("aim-assist-lock-target") && client().mouseDown(0)) ||
                       m.bval("aim-assist-sticky-targeting")) ? lockedHandle_ : 0;
    // Mode Crystals aims at end crystals; Players uses the target type. Fov is the
    // whole cone (360 = full sphere), bestTarget takes the angle off the crosshair.
    bool crystals = m.enumVal("aim-assist-mode") == "Crystals";
    const EntityInfo* t = bestTarget(snap, crystals ? "Crystals" : m.enumVal("aim-assist-target-type"),
                                     m.fval("aim-assist-range"), m.fval("aim-assist-fov") * 0.5f,
                                     m.bval("aim-assist-target-invisibles"), prefer,
                                     m.enumVal("aim-assist-target"));
    if (!t) { lockedHandle_ = 0; return; }
    if (t->handle != lockedHandle_) acquiredMs_ = nowMs();
    lockedHandle_ = t->handle;
    tgt::registerTarget(t->handle); // the consensus target: strafe/velocity/etc. agree with us
    // reaction delay: human re-acquisition pause before the aim starts moving
    float react = m.fval("aim-assist-reaction-delay");
    if (react > 0.f && nowMs() - acquiredMs_ < (uint64_t)react) return;
    float ang = snap.camera().angleTo(effPos(snap, *t));
    float minFov = m.fval("aim-assist-min-fov");
    if (minFov > 0.f && ang < minFov) return; // already aimed there
    if (m.bval("aim-assist-stop-on-hitbox") && ang < 1.5f) return; // crosshair on the hitbox: freeze
    if (m.bval("aim-assist-disable-in-range") && distTo(snap, *t) <= reachLimit()) return;
    // only-on-rotate (default on): assist the player's own turning, never hold a
    // motionless view hostage -- a still view is left alone so you can look away.
    if (m.bval("aim-assist-only-on-rotate") && viewMoved < 0.15f) return;
    Vec3 tp = aimPoint(snap, *t, m.enumVal("aim-assist-target-mode") == "Adaptive");
    // predict movement: lead the target by its per-tick velocity, scaled by ping-ish multiply
    if (m.bval("aim-assist-predict-movement")) tp = tp + (t->pos - t->prevPos) * m.fval("aim-assist-predict-multiply");
    // through-walls relaxes the visibility check
    bool visCheck = m.bval("aim-assist-visibility-check") && !m.bval("aim-assist-through-walls");
    if (visCheck && !visible(game, snap.self.eye, tp)) return;

    float tyaw = 0, tpitch = 0;
    anglesTo(snap.self.eye, tp, tyaw, tpitch);
    // randomness: per-frame jitter so the aim never moves dead straight
    float rnd = m.fval("aim-assist-randomness");
    float jitter = rnd > 0.f ? (float)(rng().next01() - 0.5) * rnd * 0.02f : 0.f;
    tyaw += jitter;
    // the rotation manager is the single rotation writer now: we submit the desired
    // rotation + our smoothing (vertical off = park the pitch on its current
    // value so it does not move), and the winning submission is applied at
    // frame end -- no more fighting with the other aim modules.
    // Speed is 0..100 (100 = near-instant). Smoothen swaps it for a glide where
    // Smoothness 100 is a very slow drift. The rotation manager's rate is 0..20.
    float speed = m.bval("aim-assist-smoothen")
        ? std::max(0.2f, (100.f - m.fval("aim-assist-smoothness")) * 0.05f)
        : m.fval("aim-assist-speed") * 0.2f;
    if (speed <= 0.f) return; // Speed 0: assist off
    bool vertical = m.bval("aim-assist-vertical");
    float pitch = vertical ? tpitch : snap.self.pitch;
    // vertical off: don't touch the pitch at all (-1), so the player's own
    // vertical mouse movement is never pulled back to a stale value
    float pitchSpeed = vertical ? m.fval("aim-assist-vertical-speed") * 0.2f : -1.f;
    // Vertical Only (crystals): fix the pitch, leave the yaw to the player
    if (m.bval("aim-assist-vertical-only") && t->kind == EntKind::Crystal) {
      tyaw = snap.self.yaw;
      pitch = tpitch;
      pitchSpeed = speed;
    }
    rot::look(tyaw, pitch, rot::Prio::Combat, speed, pitchSpeed);
    // agent modes: aim from the LIVE target/eye positions game-side (the 20 Hz
    // snapshot made the aim chase a stale point and push against the mouse)
    if (!(m.bval("aim-assist-vertical-only") && t->kind == EntKind::Crystal)) // that mode keeps your yaw
      rot::anchor(t->handle, tp - t->pos, jitter);
  }
};
REGISTER_BEHAVIOR(AimAssistB, "aim-assist");
} // namespace

// ================================================================ Hit Select (gate only, see helpers)
namespace {
struct HitSelectB : Behavior {
  // logic lives in bh::hitSelectAllows(); nothing to run per frame.
};
REGISTER_BEHAVIOR(HitSelectB, "hit-select");
} // namespace

// ================================================================ Velocity
namespace {
struct VelocityB : Behavior {
  int lastHurtTime_ = 0;
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { lastHurtTime_ = snap.self.hurtTime; return; }
    if (!snap.inGame) return;
    int ht = snap.self.hurtTime;
    if (ht > lastHurtTime_ && lastHurtTime_ >= 0) { // fresh knockback tick
      // (tgt::beginFrame already recorded the hit + the attacker for everyone)
      bool ok = true;
      // require-target: the consensus target or the tracked attacker (the
      // reference checked the tracked attacker, not whatever is under the crosshair)
      if (m.bval("velocity-require-target") && !tgt::attacker(snap) && !tgt::primary(snap)) ok = false;
      if (m.bval("velocity-require-click") && !client().mouseDown(0)) ok = false;
      if (m.bval("velocity-require-sprint") && !snap.self.sprinting) ok = false;
      if (m.bval("velocity-first-hit-only") && combat().comboHits > 1) ok = false;
      // ignore explosions: keep the full blast knockback (crystal / TNT launch)
      if (m.bval("velocity-ignore-explosions") && tgt::hurtByExplosion()) ok = false;
      std::string mode = m.enumVal("velocity-mode");
      float chance = m.fval("velocity-chance");
      if (mode == "Standard" && chance < 100.f && bh::rng().next01() * 100.f > chance) ok = false;
      if (ok) {
        // horizontal %: random share in the reference's [Horizontal min, Horizontal max] window
        float minH = m.fval("velocity-horizontal-min"), maxH = m.fval("velocity-horizontal-max");
        float h;
        if (mode == "Legit") h = std::max(minH, std::max(90.f, maxH)); // subtle only
        else h = minH + (float)bh::rng().next01() * std::max(0.f, maxH - minH);
        // kite: boosted knockback while running away from the tracked enemy
        float minK = m.fval("velocity-min-kite"), maxK = m.fval("velocity-max-kite");
        if (mode == "Standard" && maxK > 100.5f) {
          const EntityInfo* t = tgt::attacker(snap, 3000);
          if (!t) t = tgt::primary(snap);
          if (t) {
            Vec3 away = (snap.self.pos - t->pos);
            away.y = 0;
            if (away.length() > 0.01f &&
                snap.self.velocity.dot(away.normalized()) > 0.4f) // fleeing
              h = minK + (float)bh::rng().next01() * std::max(0.f, maxK - minK);
          }
        }
        // vertical %: random share in the reference's [Vertical min, Vertical max] window
        float vmin = m.fval("velocity-vertical-min"), vmax = m.fval("velocity-vertical-max");
        float v = mode == "Legit" ? 1.f
          : vmin + (float)bh::rng().next01() * std::max(0.f, vmax - vmin);
        game.scaleVelocity(h / 100.f, v / 100.f, h / 100.f);
      }
    }
    lastHurtTime_ = ht;
  }
};
REGISTER_BEHAVIOR(VelocityB, "velocity");
} // namespace

// ================================================================ Lag Range
namespace {
struct LagRangeB : Behavior {
  bool lagging_ = false;
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) {
      if (lagging_) { game.holdFakeLag(false); lagging_ = false; }
      return;
    }
    if (!snap.inGame || snap.onScreen || client().gameplayPaused()) return;
    float range = m.fval("lag-range-weapons-only"); // slider is the lag range (blocks)
    const EntityInfo* t = bestTarget(snap, "Players", range, 180.f, true);
    float d = t ? distTo(snap, *t) : 0.f;
    bool want = t && d >= 3.f && d <= range;
    if (want != lagging_) {
      lagging_ = want;
      setFakeLagging(want);
    }
    game.holdFakeLag(lagging_);
  }
  void onDisable(Module&) override {
    if (Game* g = client().game()) g->holdFakeLag(false);
    lagging_ = false;
    setFakeLagging(false);
  }
};
REGISTER_BEHAVIOR(LagRangeB, "lag-range");
} // namespace

// ================================================================ Misplace (offsets in helpers::effPos)
namespace {
struct MisplaceB : Behavior {};
REGISTER_BEHAVIOR(MisplaceB, "misplace");
} // namespace

} // namespace grinch::bh
