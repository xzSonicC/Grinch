// Ported the reference client behaviors: the utility / support modules (17). Mechanics
// follow the deobfuscated Java where the Game interface can express them; where it
// can't (render-layer effects, packet events, per-enchantment reads), the closest
// native approximation is used and noted at the site.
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

inline bool holdingEmptyBucket(const PlayerInfo& p) {
  return isId(lower(p.heldName), "bucket"); // water_/lava_ variants place, only empty scoops
}

inline std::string genName() {
  static const char* a[] = {"Swift", "Calm", "Bold", "Pale", "Iron", "Frost", "Ember", "Void", "Dusk", "Wisp"};
  static const char* b[] = {"fang", "blade", "wing", "shade", "stone", "brook", "hart", "fell", "crest", "born"};
  return std::string(a[rng().irange(0, 9)]) + b[rng().irange(0, 9)] + std::to_string(rng().irange(10, 99));
}

} // namespace

// ==================================================================== AntiTrap
namespace {
struct AntiTrapB : Behavior {
  uint64_t noteAt_ = 0;
  bool wasScreen_ = false;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;

    // The entity-hide half is render-layer (vanilla draws them); the native half
    // is the alert + the sign-screen slam below.
    float range = m.fval("antitrap-range");
    for (auto& e : s.entities) {
      if (e.dead || distTo(s, e) > range) continue;
      std::string n = lower(e.typeName);
      bool bait = (m.bval("antitrap-entities-armor-stands") && contains(n, "armor_stand")) ||
                 (m.bval("antitrap-entities-minecarts") && contains(n, "minecart")) ||
                 (m.bval("antitrap-entities-item-frames") && (contains(n, "item_frame") || contains(n, "painting"))) ||
                 (m.bval("antitrap-entities-boats") && contains(n, "boat")) ||
                 (m.bval("antitrap-entities-end-crystals") && contains(n, "end_crystal"));
      if (bait) {
        if (nowMs() > noteAt_) { client().notify("Antitrap: bait entities nearby", theme::ORANGE, 2.f); noteAt_ = nowMs() + 4000; }
        break;
      }
    }

    // anti-sign: a screen that opens without our inventory/chat key while a sign
    // sits right in front of us = a placed sign-edit screen. Slam it shut.
    if (m.bval("antitrap-anti-sign")) {
      if (s.onScreen && !wasScreen_ && !client().keyDown(keys::K_E) && !client().keyDown(keys::K_T)) {
        Vec3 b;
        if (contains(raycastBlock(g, s, b), "sign")) g.closeScreen();
      }
      wasScreen_ = s.onScreen;
    }
  }
};
REGISTER_BEHAVIOR(AntiTrapB, "antitrap");
} // namespace

// ==================================================================== Auto Armor
namespace {
struct AutoArmorB : Behavior {
  uint64_t nextSwap_ = 0;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    std::string mode = m.enumVal("auto-armor-mode");
    if (mode == "Inventory" && !s.onScreen) return;            // only inside the screen
    if (mode == "Keybind" && !client().keyDown(m.kval("auto-armor-key"))) return;
    if (nowMs() < nextSwap_) return;

    // One piece per delay window: the least-damaged of each type in the main
    // inventory, quick-move (shift-click) equips it into its armor slot.
    // Vanilla only quick-moves into EMPTY armor slots, so this fills gaps —
    // it never silently replaces what you are wearing.
    static const char* frag[4] = {"chestplate", "helmet", "leggings", "boots"};
    for (int i = 0; i < 4; i++) {
      int best = -1; float bestDmg = 1e9f;
      for (int j = 0; j < 27; j++) {
        const ItemStackInfo& it = s.self.mainInv[j];
        if (it.empty || !contains(lower(it.itemName), frag[i])) continue;
        // avoid-cursed: enchant ids aren't in the snapshot, so when it's on we
        // only take unenchanted pieces (conservative — skips good enchants too).
        if (m.bval("auto-armor-avoid-cursed") && it.enchanted) continue;
        if (it.damage < bestDmg) { bestDmg = it.damage; best = j; }
      }
      if (best >= 0) {
        g.clickSlot(9 + best, 0, "QUICK_MOVE");
        nextSwap_ = nowMs() + (uint64_t)m.fval("auto-armor-delay");
        return;
      }
    }
  }
};
REGISTER_BEHAVIOR(AutoArmorB, "auto-armor");
} // namespace

// ==================================================================== Auto Drain
namespace {
struct AutoDrainB : Behavior {
  Timer step_;
  Swapper bucket_;
  int invSlot_ = -1, invHot_ = -1; // inventory SWAP pair for the empty bucket

  bool liquidOk(Module& m, Game& g, const std::string& n, const Vec3& b) {
    std::string ln = lower(n);
    bool isWater = contains(ln, "water"), isLava = contains(ln, "lava");
    if (!isWater && !isLava) return false;
    if (isWater && m.bval("auto-drain-liquid-water")) return true;
    if (isLava && m.bval("auto-drain-liquid-lava")) return true;
    // on-web variants: liquid touching a cobweb
    static const int d[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (auto& dd : d)
      if (contains(lower(g.blockNameAt(Vec3(b.x + (float)dd[0] + 0.5f, b.y + (float)dd[1] + 0.5f, b.z + (float)dd[2] + 0.5f))), "cobweb")) {
        if (isWater && m.bval("auto-drain-liquid-water-on-web")) return true;
        if (isLava && m.bval("auto-drain-liquid-lava-on-web")) return true;
      }
    return false;
  }

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;

    // find the target liquid
    Vec3 liq{};
    bool found = false;
    if (m.enumVal("auto-drain-mode") == "Legit") { // whatever the crosshair rests on
      Vec3 b;
      std::string n = raycastBlock(g, s, b);
      if (!n.empty() && liquidOk(m, g, n, b)) { liq = b; found = true; }
    } else { // Silent Aim: nearest enabled liquid within scoop reach
      float bestD = 4.5f;
      Vec3 base = blockCoord(s.self.pos);
      for (int dy = -2; dy <= 1 && !found; dy++)
        for (int dx = -3; dx <= 3 && !found; dx++)
          for (int dz = -3; dz <= 3 && !found; dz++) {
            Vec3 b(base.x + (float)dx, base.y + (float)dy, base.z + (float)dz);
            std::string n = g.blockNameAt(Vec3(b.x + 0.5f, b.y + 0.5f, b.z + 0.5f));
            if (n.empty() || !liquidOk(m, g, n, b)) continue;
            float d = s.self.eye.distTo(Vec3(b.x + 0.5f, b.y + 0.5f, b.z + 0.5f));
            if (d < bestD) { bestD = d; liq = b; found = true; }
          }
    }
    if (!found) return;
    if (!step_.elapsed(rangeMs(m, "auto-drain-delay"))) return;

    if (holdingEmptyBucket(s.self)) {
      // scoop it: a bucket picks liquid up along the LOOK ray (liquids are not
      // clickable blocks), so Silent Aim faces it for the use and puts the camera back
      if (m.bval("auto-drain-interact")) {
        bool silent = m.enumVal("auto-drain-mode") == "Silent Aim";
        if (silent) {
          float yaw, pitch;
          anglesTo(s.self.eye, Vec3(liq.x + 0.5f, liq.y + 0.5f, liq.z + 0.5f), yaw, pitch);
          if (!silentFovOk(s, yaw, m.fval("auto-drain-silent-aim-fov"))) return; // outside the FOV: retry
          aimAction(yaw, pitch);
        }
        g.useItem();
        if (silent) silentRestore(s);
        if (m.bval("auto-drain-swap-back")) { // back to what we held before the bucket
          bucket_.back(g, s.self);
          if (invSlot_ >= 0) { g.clickSlot(invSlot_, invHot_, "SWAP"); invSlot_ = -1; invHot_ = -1; }
        }
      }
      step_.reset();
      return;
    }

    // get an empty bucket: hotbar swap, else silent inventory SWAP
    if (m.enumVal("auto-drain-swap") == "Normal" && bucket_.swapTo(g, s.self, "bucket")) {
      // swapped: scoop on the next window
    } else {
      int inv = -1;
      for (int j = 0; j < 27; j++)
        if (isId(lower(s.self.mainInv[j].itemName), "bucket") && !s.self.mainInv[j].empty) { inv = j; break; }
      if (inv >= 0) {
        invSlot_ = 9 + inv; invHot_ = s.self.hotbarIndex; // invSlot_ = menu slot
        swapToHotbar(g, invSlot_, s.self.hotbarIndex);
      } else if (m.bval("auto-drain-fallback-to-cobweb")) {
        // no bucket left: cap the liquid with cobweb instead
        int web = hotbarFind(s.self, "cobweb");
        if (web >= 0 && invq::hold(g, s.self, web, 600, this)) { // retry next tick when rate-limited
          g.useItemOn(Vec3(liq.x + 0.5f, liq.y + 0.5f, liq.z + 0.5f), liq, 1);
          invq::release(g, s.self);
          step_.reset();
        }
        return;
      } else return;
    }
    step_.reset();
  }

  void onDisable(Module& m) override {
    if (Game* g = client().game()) {
      bucket_.back(*g, client().snap().self);
      if (invSlot_ >= 0) g->clickSlot(invSlot_, invHot_, "SWAP");
    }
    invSlot_ = -1; invHot_ = -1;
    (void)m;
  }
};
REGISTER_BEHAVIOR(AutoDrainB, "auto-drain");
} // namespace

// ==================================================================== Auto Elytra
namespace {
struct AutoElytraB : Behavior {
  bool triedEquip_ = false, gliding_ = false;
  Timer step_;
  uint64_t startedAt_ = 0, spaceNext_ = 0;
  KeyEdge space_;

  void onEnable(Module& m) override { triedEquip_ = false; gliding_ = false; startedAt_ = 0; spaceNext_ = 0; (void)m; }
  void onDisable(Module& m) override { triedEquip_ = false; gliding_ = false; (void)m; }

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (!startedAt_) startedAt_ = nowMs();

    // 1) equip: quick-move an elytra from the main inventory into the chest slot.
    if (!triedEquip_) {
      for (int j = 0; j < 27; j++) {
        if (s.self.mainInv[j].empty || !contains(lower(s.self.mainInv[j].itemName), "elytra")) continue;
        g.clickSlot(9 + j, 0, "QUICK_MOVE");
        triedEquip_ = true;
        step_.reset();
        return;
      }
      triedEquip_ = true; // already worn or none around
    }

    // 2) takeoff: jump (optional), then a synthetic jump-press while falling —
    //    vanilla reads that fresh press as "start gliding".
    if (!gliding_) {
      if (m.bval("auto-elytra-require-land") && !s.self.onGround) return;
      if (!step_.elapsed(rangeMs(m, "auto-elytra-delay"))) return;
      if (m.bval("auto-elytra-auto-jump") && s.self.onGround) { g.jump(); return; }
      if (!s.self.onGround && s.self.velocity.y < -0.1f) {
        g.setKey(keys::K_SPACE, false);
        g.jump();
        gliding_ = true;
        step_.reset();
      }
      return;
    }

    // 3) firework boost while gliding (airborne, not climbing).
    bool airborne = !s.self.onGround;
    if (m.bval("auto-elytra-firework") && airborne && step_.elapsed(rangeMs(m, "auto-elytra-delay"))) {
      Swapper fw;
      if (fw.swapTo(g, s.self, "firework")) {
        g.useItem();
        fw.back(g, s.self);
        step_.reset();
      }
    }

    // space-triggered rockets while gliding (cooldown range re-rolled per rocket).
    if (m.bval("auto-elytra-firework-on-space") && airborne && space_.pressed(keys::K_SPACE) && nowMs() >= spaceNext_) {
      Swapper fw;
      if (fw.swapTo(g, s.self, "firework")) {
        g.useItem();
        fw.back(g, s.self);
        spaceNext_ = nowMs() + rangeMs(m, "auto-elytra-space-cooldown");
      }
    }

    // auto-disable after the configured flight time.
    if (m.bval("auto-elytra-auto-disable") && nowMs() - startedAt_ > (uint64_t)m.fval("auto-elytra-fly-time"))
      client().setModuleEnabled(&m, false);
  }
};
REGISTER_BEHAVIOR(AutoElytraB, "auto-elytra");
} // namespace

// ==================================================================== Auto Jump Reset
namespace {
struct AutoJumpResetB : Behavior {
  uint64_t lastHurt_ = 0;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (combat().lastHurtMs == lastHurt_) return;
    lastHurt_ = combat().lastHurtMs;
    if (nowMs() - combat().lastHurtMs > 300) return; // stale
    // jump on the hit: resets the sprint-KB coupling so the punch throws you less.
    if (rng().next01() * 100.f > m.fval("auto-jump-reset-chance")) return;
    if (!s.self.onGround) return;
    g.jump();
    g.setSprint(true);
  }
  void onDisable(Module& m) override { lastHurt_ = 0; (void)m; }
};
REGISTER_BEHAVIOR(AutoJumpResetB, "auto-jump-reset");
} // namespace

// ==================================================================== Auto Loot
namespace {
struct AutoLootB : Behavior {
  KeyEdge key_;
  bool active_ = false;
  uint64_t until_ = 0, nextDrop_ = 0;

  void onDisable(Module& m) override {
    if (Game* g = client().game()) releaseDriveKeys(*g);
    active_ = false;
    (void)m;
  }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) { releaseDriveKeys(g); return; }

    int bind = m.kval("auto-loot-key");
    if (bind) {
      if (key_.pressed(bind)) { active_ = !active_; if (active_) until_ = nowMs() + 8000; }
    } else active_ = true; // unbound: run while the module is on
    if (active_ && until_ && nowMs() > until_) active_ = false;
    if (!active_) { releaseDriveKeys(g); return; }

    // walk to the nearest ground item
    const EntityInfo* best = nullptr;
    float bd = 16.f;
    for (auto& e : s.entities) {
      if (e.kind != EntKind::Item || e.dead) continue;
      float d = distTo(s, e);
      if (d < bd) { bd = d; best = &e; }
    }
    if (best && bd > 0.8f) {
      float yaw, pitch;
      anglesTo(s.self.eye, effPos(s, *best), yaw, pitch);
      driveKeys(g, s, yaw);
      return;
    }
    releaseDriveKeys(g);

    // loot caps: drop the extras once everything is picked up
    if (nowMs() < nextDrop_) return;
    int totems = 0, pearls = 0;
    for (auto& it : s.self.hotbar) {
      std::string n = lower(it.itemName);
      if (contains(n, "totem")) totems += it.count;
      if (contains(n, "pearl")) pearls += it.count;
    }
    for (auto& it : s.self.mainInv) {
      std::string n = lower(it.itemName);
      if (contains(n, "totem")) totems += it.count;
      if (contains(n, "pearl")) pearls += it.count;
    }
    std::string hn = lower(s.self.heldName);
    if (contains(hn, "totem") && totems > (int)m.fval("auto-loot-min-totems")) { g.dropHeld(false); nextDrop_ = nowMs() + 300; }
    else if (contains(hn, "pearl") && pearls > (int)m.fval("auto-loot-min-pearls")) { g.dropHeld(false); nextDrop_ = nowMs() + 300; }
  }
};
REGISTER_BEHAVIOR(AutoLootB, "auto-loot");
} // namespace

// ==================================================================== Auto Pickaxe
namespace {
struct AutoPickaxeB : Behavior {
  bool swapped_ = false;
  int prevSlot_ = -1, invSlot_ = -1, invHot_ = -1;
  uint64_t next_ = 0;

  void restore(Game& g, const PlayerInfo& p) {
    if (!swapped_) return;
    if (prevSlot_ >= 0) invq::release(g, p);
    else if (invSlot_ >= 0) g.clickSlot(invSlot_, invHot_, "SWAP");
    prevSlot_ = -1; invSlot_ = -1; invHot_ = -1;
    swapped_ = false;
  }
  void onDisable(Module& m) override {
    if (Game* g = client().game()) restore(*g, client().snap().self);
    (void)m;
  }

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) { restore(g, s.self); return; }
    // swap out whatever you're holding while a dig is in progress so the sword
    // never eats the durability, and put it back when the dig ends.
    bool mining = client().mouseDown(0) && g.destroyStage() >= 0;
    if (!mining) { restore(g, s.self); return; }
    if (swapped_ || holdingLike(s.self, "pickaxe")) return;
    if (nowMs() < next_) return;

    // least-damaged pickaxe in the hotbar
    int slot = -1; float bd = 1e9f;
    for (int i = 0; i < 9; i++) {
      const ItemStackInfo& it = s.self.hotbar[i];
      if (it.empty || !contains(lower(it.itemName), "pickaxe")) continue;
      if (it.damage < bd) { bd = it.damage; slot = i; }
    }
    if (slot >= 0) {
      prevSlot_ = invq::originalSlot() >= 0 ? invq::originalSlot() : s.self.hotbarIndex;
      invq::hold(g, s.self, slot, 3600000, this); // held until the dig ends
      swapped_ = true;
    } else if (m.bval("auto-pickaxe-from-inventory")) {
      int inv = -1; bd = 1e9f;
      for (int j = 0; j < 27; j++) {
        const ItemStackInfo& it = s.self.mainInv[j];
        if (it.empty || !contains(lower(it.itemName), "pickaxe")) continue;
        if (it.damage < bd) { bd = it.damage; inv = j; }
      }
      if (inv >= 0) {
        invSlot_ = 9 + inv; invHot_ = s.self.hotbarIndex; // invSlot_ = menu slot
        swapToHotbar(g, invSlot_, s.self.hotbarIndex);
        swapped_ = true;
      }
    }
    if (swapped_) next_ = nowMs() + rangeMs(m, "auto-pickaxe-delay");
  }
};
REGISTER_BEHAVIOR(AutoPickaxeB, "auto-pickaxe");
} // namespace

// ==================================================================== Auto Pot
namespace {
struct AutoPotB : Behavior {
  Timer cool_;
  Swapper pot_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (s.self.health > m.fval("auto-pot-health")) return;
    bool holding = contains(lower(s.self.heldName), "splash_potion");
    if (m.enumVal("auto-pot-mode") == "While Holding" && !holding) return;
    if (!cool_.elapsed(800)) return; // gap between throws
    if (!holding && !pot_.swapTo(g, s.self, "splash_potion")) return;
    // throw straight up at the configured pitch so it lands on us; the camera
    // itself never moves.
    float sy = s.self.yaw, sp = s.self.pitch;
    rot::snap(s.self.yaw, m.fval("auto-pot-pitch"));
    g.useItem();
    rot::snap(sy, sp);
    pot_.back(g, s.self);
    cool_.reset();
  }
  void onDisable(Module& m) override {
    if (Game* g = client().game()) pot_.back(*g, client().snap().self);
    (void)m;
  }
};
REGISTER_BEHAVIOR(AutoPotB, "auto-pot");
} // namespace

// ==================================================================== Auto Text
namespace {
struct AutoTextB : Behavior {
  bool pending_ = false;
  void onEnable(Module& m) override { pending_ = true; (void)m; }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load() || !pending_) return;
    if (!s.inGame || client().gameplayPaused()) return;
    g.sendChat(m.sval("auto-text-text")); // leading / routes as a command
    pending_ = false;
    client().setModuleEnabled(&m, false); // one-shot: every bind press sends once
  }
};
REGISTER_BEHAVIOR(AutoTextB, "auto-text");
} // namespace

// ==================================================================== Enemy Faker
namespace {
struct EnemyFakerB : Behavior {
  // A target-tag overlay with a fully configurable fake identity.
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    std::string tag = std::string(m.sval("enemy-faker-name")) + " [" + m.sval("enemy-faker-gamemode") + "]";
    std::string tier = m.enumVal("enemy-faker-tier");
    if (tier != "None") tag += " " + tier;
    float sz = 16.f;
    Vec2 ts = dl.textSize(tag, sz);
    Vec2 p(s.windowW * 0.5f - ts.x * 0.5f, s.windowH - 96.f);
    dl.rectFilled(Vec2(p.x - 10.f, p.y - 5.f), Vec2(p.x + ts.x + 10.f, p.y + ts.y + 5.f), 0xB40F0F12u, 8.f);
    dl.rectFilled(Vec2(p.x - 10.f, p.y + ts.y + 1.f), Vec2(p.x + ts.x + 10.f, p.y + ts.y + 4.f), theme::ACCENT, 2.f);
    dl.text(p, tag, 0xFFE8E6E3u, sz);
  }
};
REGISTER_BEHAVIOR(EnemyFakerB, "enemy-faker");
} // namespace

// ==================================================================== Fast EXP
namespace {
struct FastExpB : Behavior {
  Timer step_;
  Swapper sw_;
  int invSlot_ = -1, invHot_ = -1;
  void onDisable(Module& m) override {
    if (Game* g = client().game()) {
      sw_.back(*g, client().snap().self);
      if (invSlot_ >= 0) g->clickSlot(invSlot_, invHot_, "SWAP");
    }
    invSlot_ = -1; invHot_ = -1;
    (void)m;
  }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;

    bool holding = contains(lower(s.self.heldName), "experience_bottle");
    std::string mode = m.enumVal("fast-exp-mode");
    // Manual: bottle spam while you hold RMB. Automatic: keep throwing while on
    // (per-armor Mending damage isn't in the snapshot — the bottles mend whatever
    // has Mending, at full throw rate).
    bool active = mode == "Automatic" || (client().mouseDown(1) && holding);
    if (!active) return;
    if (!step_.elapsed(rangeMs(m, "fast-exp-delay"))) return;

    if (!holding) {
      if (!sw_.swapTo(g, s.self, "experience_bottle")) {
        int inv = -1;
        for (int j = 0; j < 27; j++)
          if (!s.self.mainInv[j].empty && contains(lower(s.self.mainInv[j].itemName), "experience_bottle")) { inv = j; break; }
        if (inv < 0 || !m.bval("fast-exp-from-inventory")) return;
        invSlot_ = 9 + inv; invHot_ = s.self.hotbarIndex; // invSlot_ = menu slot
        swapToHotbar(g, invSlot_, s.self.hotbarIndex);
      }
    }

    if (m.bval("fast-exp-rotate-down")) { // pitch up so bottles rain onto us; camera stays
      float sy = s.self.yaw, sp = s.self.pitch;
      rot::snap(s.self.yaw, 75.f);
      g.useItem();
      rot::snap(sy, sp);
    } else {
      g.useItem();
    }
    step_.reset();
  }
};
REGISTER_BEHAVIOR(FastExpB, "fast-exp");
} // namespace

// ==================================================================== Freecam
namespace {
struct FreecamB : Behavior {
  bool active_ = false;
  void onEnable(Module&) override {
    client().setModuleEnabled(client().mm().byId("freelook"), false);
  }
  void onDisable(Module&) override {
    if (active_)
      if (Game* g = client().game()) g->setFreecam(false);
    active_ = false;
  }
  void frame(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    const Setting* freeze = m.find("freecam-freeze-body");
    if (s.inGame && g.setFreecam(true,
                                std::clamp(m.fval("freecam-speed"), 0.2f, 5.f),
                                std::clamp(m.fval("freecam-vertical"), 0.2f, 4.f),
                                !freeze || freeze->b)) {
      active_ = true;
    } else {
      if (active_) g.setFreecam(false);
      active_ = false;
      client().setModuleEnabled(&m, false);
    }
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("freecam-render-previous") || !s.inGame) return;
    Vec3 p = s.self.pos; // where your body actually is
    Box3 b{Vec3(p.x - 0.3f, p.y, p.z - 0.3f), Vec3(p.x + 0.3f, p.y + 1.8f, p.z + 0.3f)};
    drawBox3D(dl, s, b, theme::ACCENT, 1.5f);
  }
};
REGISTER_BEHAVIOR(FreecamB, "freecam");
} // namespace

// ==================================================================== Name Hider
namespace {
struct NameHiderB : Behavior {
  std::string fake_;
  uint64_t nextRoll_ = 0;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame) return;
    if (m.enumVal("name-hider-mode") == "Custom") {
      fake_ = m.sval("name-hider-custom-name");
    } else if (!m.bval("name-hider-randomize") || nowMs() >= nextRoll_) {
      fake_ = genName();
      nextRoll_ = nowMs() + (uint64_t)m.fval("name-hider-speed");
    }
    // Chat lines / F5 name replacement are vanilla text renders — that half
    // belongs to the render layer. The maintained alias is the module's state.
    (void)g;
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame || fake_.empty()) return;
    dl.text(Vec2(12.f, s.windowH - 26.f), "you: " + fake_, 0x90FFFFFFu, 13.f);
  }
};
REGISTER_BEHAVIOR(NameHiderB, "name-hider");
} // namespace

// ==================================================================== Parkour
namespace {
struct ParkourB : Behavior {
  float threshold_ = -1.f;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (!s.self.onGround) return; // mid-jump already

    int fwd = (client().keyDown(keys::K_W) ? 1 : 0) - (client().keyDown(keys::K_S) ? 1 : 0);
    int strafe = (client().keyDown(keys::K_D) ? 1 : 0) - (client().keyDown(keys::K_A) ? 1 : 0);
    if (!fwd && !strafe) { threshold_ = -1.f; return; } // standing: re-roll next approach
    if (threshold_ < 0.f) threshold_ = (float)rng().range(m.fval("parkour-distance-min"), m.fval("parkour-distance-max"));

    // movement heading from the keys
    Vec3 f = mcLookDir(s.self.yaw, 0.f);          // horizontal forward
    Vec3 r(-f.z, 0.f, f.x);                        // cross(f, up)
    Vec3 dir = f * (float)fwd + r * (float)strafe;
    if (dir.length() < 0.01f) return;
    dir = dir.normalized();

    // distance to the block edge ahead (floor disappears)
    float edge = -1.f;
    for (float d = 0.1f; d <= 3.f; d += 0.1f) {
      Vec3 q(s.self.pos.x + dir.x * d, s.self.pos.y - 0.6f, s.self.pos.z + dir.z * d);
      if (!g.blockAt(q)) { edge = d; break; }
    }
    if (edge < 0.f || edge > threshold_) return;
    g.jump(); // last-moment jump maximizes the gap covered
    threshold_ = -1.f; // re-roll for the next edge
  }
};
REGISTER_BEHAVIOR(ParkourB, "parkour");
} // namespace

// ==================================================================== Potion Refill
namespace {
struct PotionRefillB : Behavior {
  bool had_[9] = {}; // which hotbar slots held a potion last tick
  uint64_t next_ = 0;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;

    // refill the slots a potion just vanished from (drunk/thrown)
    if (nowMs() < next_) {
      for (int i = 0; i < 9; i++)
        had_[i] = !s.self.hotbar[i].empty && contains(lower(s.self.hotbar[i].itemName), "splash_potion");
      return;
    }
    for (int i = 0; i < 9; i++) {
      bool has = !s.self.hotbar[i].empty && contains(lower(s.self.hotbar[i].itemName), "splash_potion");
      if (had_[i] && !has && s.self.hotbar[i].empty) {
        // find a potion stack in the main inventory (heal-only if configured)
        for (int j = 0; j < 27; j++) {
          const ItemStackInfo& it = s.self.mainInv[j];
          if (it.empty || !contains(lower(it.itemName), "splash_potion")) continue;
          if (m.bval("potion-refill-health-pot-only") && !contains(lower(it.display), "heal")) continue;
          g.clickSlot(9 + j, i, "SWAP");
          next_ = nowMs() + rangeMs(m, "potion-refill-delay");
          break;
        }
      }
      had_[i] = has;
    }
  }
};
REGISTER_BEHAVIOR(PotionRefillB, "potion-refill");
} // namespace

// ==================================================================== Render Optimizer
namespace {
struct RenderOptimizerB : Behavior {
  // hurt-cam / fire overlay / particles / GUI tints / scoreboard / title /
  // hotbar-text / loading-screen are all vanilla render-layer effects — the
  // natives here are the light and weather halves.
  bool gamma_ = false;
  void onDisable(Module& m) override {
    Game* g = client().game();
    if (gamma_ && g) g->setGamma(1.f); // vanilla default; weather re-lerps on its own
    gamma_ = false;
    (void)m;
  }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (m.bval("render-optimizer-full-bright") && !gamma_) { g.setGamma(15.f); gamma_ = true; }
    else if (!m.bval("render-optimizer-full-bright") && gamma_) { g.setGamma(1.f); gamma_ = false; }
    // clear the rain/thunder level every tick while on; on disable vanilla's
    // own lerp brings the weather back if the world had any.
    if (m.bval("render-optimizer-remove-weather")) g.setWeather(0.f, 0.f);
  }
};
REGISTER_BEHAVIOR(RenderOptimizerB, "render-optimizer");
} // namespace

// ==================================================================== Streamer Mode
namespace {
struct StreamerModeB : Behavior {
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame) return;
    // nametags off for everyone (per-entity control / friend exclusion needs
    // render-layer name access); chat aliases likewise.
    g.setNametagsVisible(false);
    (void)s;
  }
  void onDisable(Module& m) override {
    if (Game* g = client().game()) g->setNametagsVisible(true);
    (void)m;
  }
};
REGISTER_BEHAVIOR(StreamerModeB, "streamer-mode");
} // namespace

} // namespace grinch::bh::pfx
