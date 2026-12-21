// GRINCH HUD elements with no module of their own before the Quality of Life screen:
// inventory-hud, target-info, duel-info. Placed through hudbox, dragged in that screen.
#include "modules/helpers.h"
#include "modules/managers.h"
#include "modules/heart_math.h"
#include <cmath>
#include <algorithm>
#include <map>
#include <string>

namespace grinch::bh {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

namespace {
constexpr uint32_t kCardBg = 0xE61C1C1Eu, kCardLine = 0x26FFFFFFu, kCardText = 0xFFEDEBEFu, kCardDim = 0xFFA6A3ACu;

float textH(DrawList& dl, float size) { return dl.textSize("Ag", size).y; }

// ================================================================ Inventory
// The game's item pictures live in its own renderer, out of reach here: each slot is a tile
// colored by what kind of item it is, with the item's initials and the count.
uint32_t tileColor(const std::string& n) {
  auto has = [&](const char* s) { return n.find(s) != std::string::npos; };
  if (has("totem")) return 0xFFD9A62Bu;
  if (has("potion")) return 0xFFC25BE0u;
  if (has("pearl") || has("wind_charge")) return 0xFF22A898u;
  if (has("sword") || has("_axe") || has("mace") || has("spear") || has("trident")) return 0xFF5B8DEFu;
  if (has("pickaxe") || has("shovel") || has("hoe")) return 0xFF6FB0B0u;
  if (has("helmet") || has("chestplate") || has("leggings") || has("boots") || has("elytra") || has("shield")) return 0xFF8E93A8u;
  if (has("apple") || has("carrot") || has("steak") || has("bread") || has("porkchop")) return 0xFFE0923Au;
  if (has("crystal") || has("obsidian") || has("anchor") || has("glowstone")) return 0xFF8560D0u;
  return 0xFF66666Au;
}
std::string initials(const std::string& name) {
  size_t c = name.find(':');
  std::string n = c == std::string::npos ? name : name.substr(c + 1), out;
  bool start = true;
  for (char ch : n) {
    if (ch == '_') { start = true; continue; }
    if (start && out.size() < 2) out += (char)toupper((unsigned char)ch);
    start = false;
  }
  if (out.size() == 1 && n.size() > 1) out += n[1];
  return out;
}

struct InventoryHudB : Behavior {
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !hudbox::shown(m) || !s.inGame) return;
    float scale = m.fval("inventory-hud-scale"), tile = 30.f * scale, gap = 2.f, pad = 6.f;
    bool hotbar = m.bval("inventory-hud-hotbar");
    int rows = hotbar ? 4 : 3;
    float w = pad * 2.f + 9 * tile + 8 * gap, h = pad * 2.f + rows * tile + (rows - 1) * gap;
    Vec2 tl = hudbox::place(m, s, w, h, ((float)s.windowW - w) * 0.5f, (float)s.windowH - h - 72.f);
    dl.rectFilled(tl, Vec2(tl.x + w, tl.y + h), kCardBg, 7.f);
    float nameSize = 12.f * scale, countSize = 11.f * scale;
    for (int r = 0; r < rows; r++)
      for (int c = 0; c < 9; c++) {
        const ItemStackInfo& it = r < 3 ? s.self.mainInv[r * 9 + c] : s.self.hotbar[c];
        Vec2 a(tl.x + pad + c * (tile + gap), tl.y + pad + r * (tile + gap)), b(a.x + tile, a.y + tile);
        if (it.empty) { dl.rectFilled(a, b, 0x12FFFFFFu, 3.f); continue; }
        uint32_t col = tileColor(it.itemName);
        dl.rectFilled(a, b, (col & 0x00FFFFFFu) | 0x50000000u, 3.f);
        dl.rectOutline(a, b, it.enchanted ? 0xFFD48BFFu : (col & 0x00FFFFFFu) | 0xA0000000u, 1.f, 3.f);
        std::string ab = initials(it.itemName);
        Vec2 ts = dl.textSize(ab, nameSize);
        dl.text(Vec2(a.x + (tile - ts.x) * 0.5f, a.y + (tile - ts.y) * 0.5f), ab, kCardText, nameSize);
        if (it.count > 1) {
          std::string n = std::to_string(it.count);
          Vec2 ns = dl.textSize(n, countSize);
          dl.text(Vec2(b.x - ns.x - 2.f, b.y - ns.y - 1.f), n, 0xFFFFFFFFu, countSize);
        }
      }
  }
};
REGISTER_BEHAVIOR(InventoryHudB, "inventory-hud");

// ================================================================ Target Info
struct TargetInfoB : Behavior {
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !hudbox::shown(m) || !s.inGame) return;
    const EntityInfo* t = tgt::primary(s);
    bool editing = client().hudEditing.load();
    if (!t && !editing) { m.hudW = m.hudH = 0.f; return; }
    float sc = m.fval("target-info-scale"), w = 220.f * sc, h = 70.f * sc, pad = 10.f * sc;
    Vec2 tl = hudbox::place(m, s, w, h, ((float)s.windowW - w) * 0.5f + 150.f, (float)s.windowH * 0.5f + 40.f);
    dl.rectFilled(tl, Vec2(tl.x + w, tl.y + h), kCardBg, 7.f);
    float big = 16.f * sc, sub = 13.f * sc;
    if (!t) {
      dl.text(Vec2(tl.x + pad, tl.y + pad), "No target", kCardDim, big);
      return;
    }
    dl.text(Vec2(tl.x + pad, tl.y + pad), t->name, kCardText, big);
    char dist[32];
    snprintf(dist, sizeof(dist), "%.1f m", distTo(s, *t));
    Vec2 ds = dl.textSize(dist, sub);
    dl.text(Vec2(tl.x + w - pad - ds.x, tl.y + pad + 2.f), dist, kCardDim, sub);

    float maxHp = t->maxHealth > 0.f ? t->maxHealth : 20.f, frac = std::clamp(t->health / maxHp, 0.f, 1.f);
    float by = tl.y + pad + big + 8.f * sc, bh = 6.f * sc, bw = w - pad * 2.f;
    dl.rectFilled(Vec2(tl.x + pad, by), Vec2(tl.x + pad + bw, by + bh), 0x26FFFFFFu, bh * 0.5f);
    uint32_t col = frac > 0.5f ? 0xFF4CC38Au : frac > 0.25f ? 0xFFE0B341u : 0xFFE5534Bu;
    if (frac > 0.f) dl.rectFilled(Vec2(tl.x + pad, by), Vec2(tl.x + pad + bw * frac, by + bh), col, bh * 0.5f);
    char line[48];
    snprintf(line, sizeof(line), t->absorption > 0.f ? "%.1f + %.1f hp   %.0f armor" : "%.1f hp   %.0f armor", t->health,
             t->absorption > 0.f ? t->absorption : t->armor, t->armor);
    dl.text(Vec2(tl.x + pad, by + bh + 4.f * sc), line, kCardDim, sub);
  }
};
REGISTER_BEHAVIOR(TargetInfoB, "target-info");

// ================================================================ Duel Info
// Counted from what this client sees since the current opponent became the target. A thrown
// potion belongs to whichever of the two it first appeared closest to.
struct DuelInfoB : Behavior {
  uint64_t opp_ = 0;
  std::string name_;
  int64_t stamp_ = 0;
  int myHits_ = 0, theirHits_ = 0, myPots_ = 0, theirPots_ = 0, lastHurt_ = 0;
  std::map<uint64_t, bool> pots_; // thrown potions already counted

  void frame(Module& m, Game&, const GameSnapshot& s) override {
    if (!m.enabled.load() || !s.inGame) return;
    const EntityInfo* t = tgt::primary(s);
    if (t && t->handle != opp_) {
      opp_ = t->handle; name_ = t->name; stamp_ = t->dmgStamp;
      myHits_ = theirHits_ = myPots_ = theirPots_ = 0;
    }
    const EntityInfo* o = opp_ ? byHandle(s, opp_) : nullptr;
    if (o) {
      if (o->dmgStamp != stamp_) {
        stamp_ = o->dmgStamp;
        if (o->dmgAttacker == s.self.id && hearts::isMelee(o->dmgType)) myHits_++;
      }
      if (s.self.hurtTime > lastHurt_ && distTo(s, *o) < 7.f) theirHits_++;
    }
    lastHurt_ = s.self.hurtTime;

    std::map<uint64_t, bool> seen;
    for (auto& e : s.entities) {
      if (e.typeName.find("potion") == std::string::npos) continue;
      seen[e.handle] = true;
      if (pots_.count(e.handle) || !o) continue;
      float mine = (e.pos - s.self.pos).length(), theirs = (e.pos - o->pos).length();
      if (std::min(mine, theirs) > 4.f) continue;
      (mine <= theirs ? myPots_ : theirPots_)++;
    }
    pots_.swap(seen);
  }

  void row(DrawList& dl, Vec2 at, float w, float sc, const char* label, int mine, int theirs) {
    float big = 15.f * sc, sub = 13.f * sc, chip = 22.f * sc;
    std::string lead = std::to_string(mine - theirs);
    Vec2 cs = dl.textSize(lead, sub);
    dl.rectFilled(at, Vec2(at.x + chip, at.y + chip), 0x1FFFFFFFu, 4.f);
    dl.text(Vec2(at.x + (chip - cs.x) * 0.5f, at.y + (chip - cs.y) * 0.5f), lead, kCardText, sub);
    dl.text(Vec2(at.x + chip + 8.f * sc, at.y + (chip - textH(dl, big)) * 0.5f), label, kCardText, big);
    char score[24];
    snprintf(score, sizeof(score), "%02d / %02d", mine, theirs);
    Vec2 ss = dl.textSize(score, sub);
    dl.text(Vec2(at.x + w - ss.x, at.y + (chip - ss.y) * 0.5f), score, kCardDim, sub);
    // the balance: centered when even, towards you when you lead
    float y = at.y + chip + 12.f * sc, total = (float)(mine + theirs);
    float t = total > 0.f ? 0.5f + 0.5f * (mine - theirs) / total : 0.5f;
    dl.rectFilled(Vec2(at.x, y - 1.f), Vec2(at.x + w, y + 1.f), 0x26FFFFFFu, 1.f);
    Vec2 knob(at.x + w * t, y);
    dl.circleFilled(knob, 4.f * sc, theme::hueColor(guiHue()), 0, 12);
  }

  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !hudbox::shown(m) || !s.inGame) return;
    bool editing = client().hudEditing.load();
    if (!opp_ && !editing) { m.hudW = m.hudH = 0.f; return; }
    float sc = m.fval("duel-info-scale"), w = 240.f * sc, pad = 12.f * sc, rowH = 50.f * sc, nameH = 30.f * sc;
    float h = pad * 2.f + nameH + 2.f * rowH;
    Vec2 tl = hudbox::place(m, s, w, h, (float)s.windowW - w - 24.f, (float)s.windowH * 0.5f - h * 0.5f);
    dl.rectFilled(tl, Vec2(tl.x + w, tl.y + h), kCardBg, 7.f);
    float nameSize = 15.f * sc;
    dl.circle(Vec2(tl.x + pad + 6.f * sc, tl.y + pad + 9.f * sc), 5.5f * sc, kCardDim, 16, 1.5f);
    dl.circleFilled(Vec2(tl.x + pad + 6.f * sc, tl.y + pad + 9.f * sc), 1.8f * sc, kCardDim, 0, 10);
    dl.text(Vec2(tl.x + pad + 20.f * sc, tl.y + pad), name_.empty() ? "No opponent yet" : name_, name_.empty() ? kCardDim : kCardText, nameSize);
    float y = tl.y + pad + nameH, rw = w - pad * 2.f;
    row(dl, Vec2(tl.x + pad, y), rw, sc, "Potions", myPots_, theirPots_);
    row(dl, Vec2(tl.x + pad, y + rowH), rw, sc, "Sword Hits", myHits_, theirHits_);
  }
};
REGISTER_BEHAVIOR(DuelInfoB, "duel-info");
} // namespace
} // namespace grinch::bh
