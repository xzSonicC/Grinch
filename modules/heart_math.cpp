// Heart Indicators Math: a health number that does not come from the game's health value.
// Every player starts full; each damage event the client sees (its type, attacker and
// position, never its amount) is priced from the gear on both sides, fire ticks and falls
// included, then taken from modelled absorption and health. Eating, totems and regeneration
// add back. See heart_math.h for the formulas.
#include "modules/heart_math.h"
#include "modules/port_helpers.h"
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace grinch::bh::pfx {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

namespace {
// What the game's food data gives (Consumables): regeneration II heals 1 per 25 ticks.
constexpr float kRegen2PerSec = 0.8f;

inline uint32_t withAlpha(uint32_t c, float a) { return (c & 0x00FFFFFFu) | ((uint32_t)(a * 255.f) << 24); }

struct HeartTrack {
  float hp = 20.f, maxHp = 20.f, absorption = 0.f;
  float regen = 0.f;                 // extra HP per second from food, until regenUntil
  uint64_t regenUntil = 0, absUntil = 0;
  int64_t stamp = -1;                // the last damage event already priced
  float lastHit = 0.f;
  uint64_t lastHitAt = 0, lastSeen = 0, lastStep = 0;
  float peakY = 0.f, landedFall = 0.f;
  uint64_t landedAt = 0;
  bool wasGround = true, wasDead = false;
  std::string eating;                // the food being eaten
  uint64_t eatStart = 0;
  float reportedAbs = 0.f;
};

struct Swing { uint64_t at = 0; };   // a player's last hit: paces their attack charge
struct RecentCrystal { Vec3 pos; uint64_t seen = 0; };

bool holdingTotem(const EntityInfo& e) {
  return contains(e.mainHand, "totem_of_undying") || contains(e.offHand, "totem_of_undying");
}

struct HeartIndicatorsMathB : Behavior {
  std::unordered_map<uint64_t, HeartTrack> tracks_;
  std::unordered_map<int, Swing> swings_;
  std::unordered_map<int, RecentCrystal> crystals_;
  // our own swing, kept from just before the game reset the charge
  float prevCharge_ = 1.f, swingCharge_ = 1.f;
  bool prevCritReady_ = false, swingCrit_ = false;
  float prevFall_ = 0.f, swingFall_ = 0.f;
  uint64_t swingAt_ = 0;

  void onDisable(Module&) override { tracks_.clear(); swings_.clear(); crystals_.clear(); }

  void trackSelfSwing(const GameSnapshot& s) {
    float c = s.self.attackStrength;
    if (c < prevCharge_ - 0.2f) { // the charge just dropped: that was a swing
      swingCharge_ = prevCharge_;
      swingCrit_ = prevCritReady_;
      swingFall_ = prevFall_;
      swingAt_ = nowMs();
    }
    prevCharge_ = c;
    prevCritReady_ = s.self.fallDistance > 0.f && !s.self.onGround && !s.self.sprinting && !s.self.inWater;
    prevFall_ = s.self.fallDistance;
  }

  // Raw melee damage of `attackerId`'s hit: our own numbers when it is us, an estimate
  // from what can be seen of anyone else.
  float meleeOf(const GameSnapshot& s, int attackerId, int& breach) {
    breach = 0;
    if (attackerId == s.self.id || attackerId == 0) {
      bool recent = nowMs() - swingAt_ < 1500;
      breach = s.self.gear.breach;
      return hearts::meleeRaw(s.self.heldName, s.self.gear, recent ? swingCharge_ : 1.f, recent && swingCrit_, recent ? swingFall_ : 0.f);
    }
    for (auto& a : s.entities) {
      if (a.id != attackerId || a.kind != EntKind::Player) continue;
      uint64_t now = nowMs();
      Swing& sw = swings_[attackerId];
      float period = 1000.f / std::max(0.1f, hearts::weaponSpeed(a.mainHand));
      float charge = sw.at ? std::min(1.f, (now - sw.at) / period) : 1.f;
      sw.at = now;
      bool falling = !a.onGround && a.pos.y < a.prevPos.y;
      float fallen = 0.f;
      auto it = tracks_.find(a.handle);
      if (it != tracks_.end() && !a.onGround) fallen = std::max(0.f, it->second.peakY - a.pos.y);
      breach = a.gear.breach;
      return hearts::meleeRaw(a.mainHand, a.gear, charge, falling && !a.sprinting, fallen);
    }
    return -1.f;
  }

  const GearInfo* gearOf(const GameSnapshot& s, int id) {
    if (id == s.self.id) return &s.self.gear;
    for (auto& a : s.entities) if (a.id == id) return &a.gear;
    return nullptr;
  }

  // What this damage event took, before anything could be subtracted.
  float price(Module& m, Game& g, const GameSnapshot& s, const EntityInfo& e, HeartTrack& t) {
    const std::string& type = e.dmgType;
    int breach = 0;
    float raw = -1.f;

    if (hearts::isExplosion(type) && !hearts::typeIn(type, { "fireworks" })) {
      // no amount in the event: rebuild the blast (range, line of sight, armor)
      Vec3 at = e.dmgPos;
      bool have = e.dmgHasPos;
      float power = hearts::typeIn(type, { "bad_respawn_point" }) ? kPowerAnchor : kPowerCrystal;
      if (!have) { // the crystal is usually gone by now: the closest one seen a moment ago
        float best = 13.f;
        uint64_t now = nowMs();
        for (auto& kv : crystals_) {
          float d = kv.second.pos.distTo(e.pos);
          if (now - kv.second.seen < 1500 && d < best) { best = d; at = kv.second.pos; have = true; }
        }
      }
      if (have) {
        BlastTarget bt = blastTarget(e);
        hearts::armorTotals(e.gear, bt.armor, bt.toughness);
        bt.resistance = e.resistance;
        bt.epf = e.gear.protection + 2 * e.gear.blastProt;
        return blastDamage(g, s, at, power, bt);
      }
      raw = m.fval("heart-indicators-math-unknown-hit") * 2.f;
    } else if (hearts::isMelee(type)) {
      raw = meleeOf(s, e.dmgAttacker, breach);
    } else if (hearts::typeIn(type, { "arrow" })) {
      const GearInfo* shooter = gearOf(s, e.dmgAttacker);
      raw = hearts::arrowRaw(shooter ? *shooter : GearInfo{});
    } else if (hearts::typeIn(type, { "fall", "stalagmite" })) {
      // it has usually just landed
      float d = !e.onGround ? t.peakY - e.pos.y : nowMs() - t.landedAt < 1000 ? t.landedFall : 0.f;
      raw = hearts::fallRaw(d);
    } else {
      raw = hearts::fixedRaw(type);
    }
    if (raw < 0.f) raw = m.fval("heart-indicators-math-unknown-hit"); // a mob's hit, a modded source...
    return hearts::applyDefenses(raw, type, e.gear, e.resistance, breach);
  }

  void step(Module& m, Game& g, const GameSnapshot& s, const EntityInfo& e) {
    uint64_t now = nowMs();
    HeartTrack& t = tracks_[e.handle];
    bool fresh = t.lastSeen == 0;
    t.lastSeen = now;
    if (fresh) { t.stamp = e.dmgStamp; t.peakY = e.pos.y; t.lastStep = now; t.wasGround = e.onGround; }
    t.maxHp = e.maxHealth > 0.f ? e.maxHealth : 20.f;

    // died: a new life starts full
    if (e.dead) { t.wasDead = true; t.hp = 0.f; t.absorption = 0.f; t.regen = 0.f; t.eating.clear(); t.stamp = e.dmgStamp; return; }
    if (t.wasDead) { t.wasDead = false; t.hp = t.maxHp; t.peakY = e.pos.y; }

    // falls
    if (e.onGround) {
      if (!t.wasGround) { t.landedFall = std::max(0.f, t.peakY - e.pos.y); t.landedAt = now; }
      t.peakY = e.pos.y;
    } else {
      t.peakY = std::max(t.peakY, e.pos.y);
    }
    t.wasGround = e.onGround;

    // absorption: the synced value when there is one, else the modelled hearts until they run out
    if (e.absorption != t.reportedAbs) {
      t.reportedAbs = e.absorption;
      t.absorption = e.absorption;
      t.absUntil = 0;
    }
    if (t.absUntil && now >= t.absUntil) { t.absorption = 0.f; t.absUntil = 0; }

    // food: finished eating = it was being used for the full 1.6 s and then stopped
    std::string food = !e.usingItem ? "" : contains(e.mainHand, "golden_apple") ? e.mainHand : contains(e.offHand, "golden_apple") ? e.offHand : "";
    if (food != t.eating) {
      if (!t.eating.empty() && now - t.eatStart >= 1400) {
        bool god = contains(t.eating, "enchanted");
        t.regen = kRegen2PerSec;
        t.regenUntil = now + (god ? 20000 : 5000);
        t.absorption = std::max(t.absorption, god ? 16.f : 4.f);
        t.absUntil = now + 120000;
      }
      t.eating = food;
      t.eatStart = now;
    }

    // heal
    float dt = std::min(1.f, (now - t.lastStep) / 1000.f);
    t.lastStep = now;
    float perSec = m.fval("heart-indicators-math-regen") + (now < t.regenUntil ? t.regen : 0.f);
    t.hp = std::min(t.maxHp, t.hp + perSec * dt);

    // damage
    if (e.dmgStamp != t.stamp) {
      t.stamp = e.dmgStamp;
      if (!e.dmgType.empty()) {
        float dmg = price(m, g, s, e, t);
        float fromAbs = std::min(t.absorption, dmg);
        t.absorption -= fromAbs;
        t.hp -= dmg - fromAbs;
        t.lastHit = dmg;
        t.lastHitAt = now;
      }
    }
    // down to nothing without dying: a totem, or the math ran ahead of the truth
    if (t.hp <= 0.f) {
      if (holdingTotem(e)) { t.hp = 1.f; t.absorption = 8.f; t.absUntil = now + 5000; t.regen = kRegen2PerSec; t.regenUntil = now + 45000; }
      else t.hp = 0.5f;
    }
  }

  void frame(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load() || !s.inGame) { if (!s.inGame) tracks_.clear(); return; }
    trackSelfSwing(s);
    uint64_t now = nowMs();
    for (auto& e : s.entities) {
      if (e.kind == EntKind::Crystal) { crystals_[e.id] = RecentCrystal{ e.pos, now }; continue; }
      if (e.kind == EntKind::Player) step(m, g, s, e);
    }
    for (auto it = crystals_.begin(); it != crystals_.end(); )
      it = now - it->second.seen > 3000 ? crystals_.erase(it) : std::next(it);
    for (auto it = tracks_.begin(); it != tracks_.end(); )
      it = now - it->second.lastSeen > 30000 ? tracks_.erase(it) : std::next(it);
  }

  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    for (auto& e : s.entities) {
      if (e.kind != EntKind::Player || e.dead || !isEnemyOf(s, e, true) || distTo(s, e) > 64.f) continue;
      auto it = tracks_.find(e.handle);
      if (it == tracks_.end()) continue;
      const HeartTrack& t = it->second;
      Vec2 tl, br;
      if (!projBox(s, entBox(e, 0.f), tl, br)) continue;

      float frac = t.maxHp > 0.f ? std::clamp(t.hp / t.maxHp, 0.f, 1.f) : 0.f;
      float w = br.x - tl.x;
      Vec2 barTl(tl.x, tl.y - 12.f), barBr(tl.x + w, tl.y - 8.f);
      dl.rectFilled(barTl, barBr, 0xC80F0F12u, 2.f);
      uint32_t col = frac > 0.5f ? theme::GREEN : (frac > 0.25f ? theme::YELLOW : theme::RED);
      dl.rectFilled(barTl, Vec2(barTl.x + w * frac, barBr.y), withAlpha(col, 0.85f), 2.f);
      if (t.absorption > 0.f) { // the gold hearts, over the end of the bar
        float af = std::min(1.f, t.absorption / t.maxHp);
        dl.rectFilled(Vec2(barBr.x - w * af, barTl.y), barBr, withAlpha(theme::YELLOW, 0.9f), 2.f);
      }

      char txt[48];
      if (t.absorption > 0.05f) snprintf(txt, sizeof(txt), "%.1f +%.1f", t.hp, t.absorption);
      else snprintf(txt, sizeof(txt), "%.1f", t.hp);
      std::string line = txt;
      if (m.bval("heart-indicators-math-compare")) {
        snprintf(txt, sizeof(txt), "  (game %.1f)", e.health + e.absorption);
        line += txt;
      }
      Vec2 ts = dl.textSize(line, 12.f);
      dl.text(Vec2(tl.x + w * 0.5f - ts.x * 0.5f, barTl.y - ts.y - 2.f), line, 0xFFE8E6E3u, 12.f);

      if (m.bval("heart-indicators-math-last-hit") && nowMs() - t.lastHitAt < 1200 && t.lastHit > 0.f) {
        snprintf(txt, sizeof(txt), "-%.1f", t.lastHit);
        dl.text(Vec2(br.x + 4.f, barTl.y - 2.f), txt, theme::RED, 12.f);
      }
    }
  }
};
REGISTER_BEHAVIOR(HeartIndicatorsMathB, "heart-indicators-math");
} // namespace
} // namespace grinch::bh::pfx
