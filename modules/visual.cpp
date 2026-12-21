// GRINCH visual behaviors (15 modules): hud, name-tags, outlines, trajectories, block-esp,
// radar, freelook, target-indicator, chat, player-esp, chams, fireballs, item-esp,
// bed-plates, tracers.
#include "modules/helpers.h"
#include "modules/managers.h"
#include "core/branding.h"
#include <cmath>
#include <algorithm>
#include <cctype>
#include <queue>
#include <sstream>
#include <vector>

namespace grinch::bh {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

static const char* kClientVer = "1.0";

// Players visible to visual modules: not dead, not bot-filtered, invisible honored.
static bool entityShown(const GameSnapshot& s, const EntityInfo& e, bool invisiblesOk) {
  (void)s;
  if (e.dead || e.kind != EntKind::Player) return false;
  if (e.invisible && !invisiblesOk) return false;
  Module* ab = client().mm().byId("anti-bot");
  if (ab && ab->enabled.load() && ab->bval("anti-bot-ignore-for-visuals") && isBotMarked(e.handle)) return false;
  return true;
}
static float chunkRange(float chunks) { return chunks <= 0.f ? 100000.f : chunks * 16.f; }

// Color lerp in 0xAARRGGBB.
static uint32_t lerpColor(uint32_t a, uint32_t b, float t) {
  t = std::max(0.f, std::min(1.f, t));
  uint32_t ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab_ = a & 0xFF, aa = (a >> 24) & 0xFF;
  uint32_t br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF, ba = (b >> 24) & 0xFF;
  uint32_t r = ar + (uint32_t)((br - ar) * t), g = ag + (uint32_t)((bg - ag) * t);
  uint32_t bl = ab_ + (uint32_t)((bb - ab_) * t), al = aa + (uint32_t)((ba - aa) * t);
  return (al << 24) | (r << 16) | (g << 8) | bl;
}
static uint32_t withAlpha(uint32_t c, uint32_t alpha) { return (c & 0x00FFFFFFu) | (alpha << 24); }

// ================================================================ HUD
namespace {
struct HudB : Behavior {
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load() || !hudbox::shown(m)) return;
    float scale = m.fval("hud-scale");
    float base = 16.f * scale;
    bool lowercase = m.bval("hud-lower-case"); // not `lower`: that's the string helper
    bool bg = m.bval("hud-background");
    float hue = guiHue();
    struct Row { std::string text; uint32_t color; float w; };
    std::vector<Row> rows;

    // ---- module list (sorted by width like the GRINCH pages)
    if (client().worldModulesAvailable() && m.bval("hud-module-list")) {
      bool hideC = m.bval("hud-hide-combat"), hideV = m.bval("hud-hide-visuals");
      bool hideM = m.bval("hud-hide-movement"), hideU = m.bval("hud-hide-utility");
      client().mm().forEach([&](Module* mod) {
        if (!mod->enabled.load()) return;
        if (mod->id == "hud") return;
        if (mod->category == Category::Combat && hideC) return;
        if (mod->category == Category::Visual && hideV) return;
        if (mod->category == Category::Movement && hideM) return;
        if (mod->category == Category::Utility && hideU) return;
        std::string label = mod->name;
        if (m.bval("hud-show-module-details")) {
          int shown = 0;
          for (auto& st : mod->settings) {
            if (shown >= 2) break;
            if (st.type == SettingType::Float) {
              char buf[32]; snprintf(buf, sizeof(buf), " %.2f", st.f); label += buf; shown++;
            } else if (st.type == SettingType::Enum) {
              label += " " + (st.i >= 0 && st.i < (int)st.options.size() ? st.options[st.i] : ""); shown++;
            }
          }
        }
        if (m.bval("hud-show-binds")) {
          for (auto& st : mod->settings)
            if (st.type == SettingType::Key && st.key) { label += " [" + keys::name(st.key) + "]"; break; }
        }
        if (lowercase) label = lower(label);
        rows.push_back({label, 0, 0.f});
      });
    }
    float size = 15.f * m.fval("hud-module-scale") * scale;
    for (auto& r : rows) r.w = dl.textSize(r.text, size).x;
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.w > b.w; });

    // ---- one block: logo, watermark, list. On the right half of the screen it lines up on the right.
    std::string logo = lowercase ? lower(branding::name) : branding::name;
    std::string wm = logo;
    if (m.bval("hud-show-version")) wm += std::string(" ") + kClientVer;
    if (m.bval("hud-fps-counter")) wm += " | " + std::to_string(client().fps) + " fps";
    bool showLogo = m.bval("hud-logo"), showWm = m.bval("hud-watermark");
    float logoW = showLogo ? dl.textSize(logo, base * 1.4f).x : 0.f;
    float wmW = showWm ? dl.textSize(wm, base * 0.8f).x : 0.f;
    float blockW = std::max({ logoW, wmW, rows.empty() ? 0.f : rows[0].w, 60.f }) + 8.f;
    float blockH = (showLogo ? base * 1.4f + 4.f : 0.f) + (showWm ? base * 0.8f + 6.f : 0.f) + rows.size() * (size + 4.f);
    Vec2 tl = hudbox::place(m, snap, blockW, std::max(blockH, 20.f), (float)snap.windowW - blockW - 8.f, 10.f);
    bool right = tl.x + blockW * 0.5f > snap.windowW * 0.5f;
    auto lineX = [&](float w) { return right ? tl.x + blockW - w - 4.f : tl.x + 4.f; };
    float y = tl.y;
    bool shadow = m.bval("hud-drop-shadow");

    if (showLogo) {
      float lx = lineX(logoW);
      for (size_t i = 0; i < logo.size(); i++) {
        uint32_t c = theme::hueColor(hue, 0.8f + 0.2f * (float)i / std::max(1, (int)logo.size() - 1));
        dl.text(Vec2(lx, y), std::string(1, logo[i]), c, base * 1.4f);
        lx += dl.textSize(std::string(1, logo[i]), base * 1.4f).x;
      }
      y += base * 1.4f + 4.f;
    }
    if (showWm) {
      float wx = lineX(wmW);
      if (bg) dl.rectFilled(Vec2(wx - 3.f, y - 3.f), Vec2(wx + wmW + 3.f, y + base * 0.8f + 3.f), 0xD0111111u, 6.f);
      if (shadow) dl.text(Vec2(wx, y + 1.f), wm, 0x99000000u, base * 0.8f);
      dl.text(Vec2(wx, y), wm, theme::TEXT, base * 0.8f);
      y += base * 0.8f + 6.f;
    }
    for (size_t i = 0; i < rows.size(); i++) {
      uint32_t col = theme::hueColor(hue, 1.f - 0.15f * (rows.size() > 1 ? (float)i / (float)(rows.size() - 1) : 0.f));
      float rx = lineX(rows[i].w);
      if (bg) dl.rectFilled(Vec2(rx - 4.f, y - 2.f), Vec2(rx + rows[i].w + 4.f, y + size + 2.f), 0xD0111111u, 6.f);
      if (shadow) dl.text(Vec2(rx - 1.f, y + 1.f), rows[i].text, 0x99000000u, size);
      dl.text(Vec2(rx, y), rows[i].text, col, size);
      y += size + 4.f;
    }

    // notifications: drawn by the client every frame (drawNotifications below),
    // so bind presses show even with the HUD off; hud-notifications hides them
  }
};
REGISTER_BEHAVIOR(HudB, "hud");
} // namespace

// Toasts (module toggles, bind presses): bottom-right, newest at the bottom,
// stacked upward; each slides in from the right and fades out at the end.
void drawNotifications(const GameSnapshot& snap, DrawList& dl, float scale) {
  float ny = (float)snap.windowH - 12.f;
  uint64_t now = nowMs();
  auto& ns = client().notifications;
  for (auto it = ns.rbegin(); it != ns.rend(); ++it) {
    const Notification& n = *it;
    float age = (float)(now - n.born) / 1000.f;
    float remain = n.life - age;
    if (remain < 0) continue;
    float alpha = remain < 0.4f ? remain / 0.4f : 1.f;
    float in = std::min(1.f, age / 0.15f);           // slide-in progress
    float slide = (1.f - in) * (1.f - in) * 40.f;     // ease-out from 40px right
    float size = 14.f * scale;
    Vec2 ts = dl.textSize(n.text, size);
    float w = ts.x + 26.f, h = ts.y + 14.f;
    Vec2 tl((float)snap.windowW - 12.f - w + slide, ny - h);
    dl.rectFilled(tl, Vec2(tl.x + w, tl.y + h), withAlpha(0x1A1A1Eu, (uint32_t)(0xE6 * alpha * in)), 7.f);
    dl.rectFilled(Vec2(tl.x + 6.f, tl.y + 5.f), Vec2(tl.x + 9.f, tl.y + h - 5.f),
                  withAlpha(n.color, (uint32_t)(0xFF * alpha * in)), 1.5f);
    // remaining-life bar along the bottom edge
    float lifeFrac = std::max(0.f, std::min(1.f, remain / n.life));
    dl.rectFilled(Vec2(tl.x + 7.f, tl.y + h - 2.f), Vec2(tl.x + 7.f + (w - 14.f) * lifeFrac, tl.y + h - 1.f),
                  withAlpha(n.color, (uint32_t)(0x70 * alpha * in)), 0.f);
    dl.text(Vec2(tl.x + 16.f, tl.y + 7.f), n.text, withAlpha(theme::TEXT, (uint32_t)(0xFF * alpha * in)), size);
    ny = tl.y - 6.f;
  }
}

// ================================================================ Name Tags
namespace {
struct NameTagsB : Behavior {
  bool hidden_ = false;
  uint64_t rehideAt_ = 0;
  void onDisable(Module&) override {
    if (hidden_)
      if (Game* g = client().game()) g->setNametagsVisible(true);
    hidden_ = false;
    rehideAt_ = 0;
  }
  void frame(Module& m, Game& g, const GameSnapshot& snap) override {
    if (m.enabled.load() && snap.inGame && m.bval("name-tags-remove-default-tags")) {
      // repeated: players join, servers update their teams
      if (nowMs() >= rehideAt_) { g.setNametagsVisible(false); hidden_ = true; rehideAt_ = nowMs() + 1000; }
    } else if (hidden_) {
      g.setNametagsVisible(true);
      hidden_ = false;
      rehideAt_ = 0;
    }
  }

  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    float maxDist = chunkRange(m.fval("name-tags-range"));
    bool invisibles = m.bval("name-tags-invisibles");
    bool vanilla = m.bval("name-tags-vanilla-tags");

    for (auto& e : snap.entities) {
      if (!entityShown(snap, e, invisibles)) continue;
      if (e.kind != EntKind::Player) continue;
      Vec3 p = effPos(snap, e);
      if (snap.self.pos.distTo(p) > maxDist) continue;
      Vec3 tagPos(p.x, p.y + e.size.y + 0.35f, p.z);
      Vec2 sp;
      if (!w2s(snap, tagPos, sp)) continue;

      std::string label = e.name;
      uint32_t nameColor = entityColor(snap, e, 0);
      bool friendColored = e.friend_ && nameColor == theme::GREEN;
      bool hasTeamColor = e.teamColor != 0xFFFFFFFFu;
      bool teamColored = !friendColored && hasTeamColor && m.bval("name-tags-team-color");
      if (teamColored) nameColor = e.teamColor;
      else if (m.bval("name-tags-override-name-color") || (hasTeamColor && !friendColored)) nameColor = theme::ACCENT;
      if (m.bval("name-tags-health")) {
        float hp = std::max(0.f, e.health);
        char buf[32]; snprintf(buf, sizeof(buf), " %.1f", hp);
        label += buf;
      }
      if (m.bval("name-tags-distance")) {
        char buf[32]; snprintf(buf, sizeof(buf), " %dm", (int)snap.self.pos.distTo(p));
        label += buf;
      }
      if (m.bval("name-tags-totem-pops") && e.kind == EntKind::Player) {
        int n = pops::count(e.handle);
        if (n > 0) { char buf[24]; snprintf(buf, sizeof(buf), " -%d", n); label += buf; }
      }

      float size = 15.f;
      if (m.bval("name-tags-distance-scaling")) {
        float d = snap.self.pos.distTo(p);
        size = std::max(9.f, std::min(18.f, 260.f / std::max(4.f, d)));
      }
      Vec2 ts = dl.textSize(label, size);
      Vec2 tl(sp.x - ts.x * 0.5f, sp.y - ts.y);
      if (!vanilla) {
        // black, dark blue, dark red and dark purple names need a light tag to be read at all
        float lum = 0.2126f * ((nameColor >> 16) & 0xFF) + 0.7152f * ((nameColor >> 8) & 0xFF) + 0.0722f * (nameColor & 0xFF);
        uint32_t back = teamColored && lum < 50.f ? 0xCCD8D8D8u : 0xAA111111u;
        dl.rectFilled(Vec2(tl.x - 5.f, tl.y - 3.f), Vec2(tl.x + ts.x + 5.f, tl.y + ts.y + 3.f), back, 5.f);
        dl.rectFilled(Vec2(tl.x - 5.f, tl.y - 3.f), Vec2(tl.x - 2.f, tl.y + ts.y + 3.f), teamColored ? nameColor : 0xFF9510ACu, 5.f);
      }
      if (m.bval("name-tags-health")) { // heart glyph colored by health
        float hr = std::max(0.f, std::min(1.f, e.health / e.maxHealth));
        dl.text(Vec2(tl.x, tl.y), "\x7", lerpColor(theme::RED, theme::GREEN, hr), size);
        dl.text(Vec2(tl.x + dl.textSize("\x7", size).x + 3.f, tl.y), label, teamColored ? nameColor : theme::TEXT, size);
      } else {
        dl.text(tl, label, nameColor, size);
      }
      if (e.invisible) dl.text(Vec2(tl.x, tl.y - size - 2.f), "(invisible)", theme::TEXT_DIM, size * 0.8f);
    }
  }
};
REGISTER_BEHAVIOR(NameTagsB, "name-tags");
} // namespace

// ================================================================ Outlines (glow hulls)
namespace {
struct OutlinesB : Behavior {
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    float th = m.fval("outlines-thickness");
    float glow = m.fval("outlines-glow");
    int passes = std::max(1, (int)(glow * 0.7f));
    for (auto& e : snap.entities) {
      if (!entityShown(snap, e, true)) continue;
      Box3 b = entBox(e, 0.f);
      Vec2 tl, br;
      if (!projBox(snap, b, tl, br)) continue;
      uint32_t col = entityColor(snap, e, m.bval("outlines-enemy-color") ? theme::ACCENT : 0);
      for (int i = 0; i < passes; i++) {
        float grow = (float)i * 1.2f;
        uint32_t alpha = (uint32_t)(0xB0 * (1.f - (float)i / passes));
        uint32_t c = withAlpha(col, alpha);
        dl.rectOutline(Vec2(tl.x - grow, tl.y - grow), Vec2(br.x + grow, br.y + grow),
                       c, th, 3.f + grow * 0.8f);
      }
    }
  }
};
REGISTER_BEHAVIOR(OutlinesB, "outlines");
} // namespace

// ================================================================ Trajectories
namespace {
struct TrajectoriesB : Behavior {
  uint64_t pullStartMs_ = 0;
  bool pulling_ = false;

  struct Sim { Vec3 pos, vel; };
  // Step a projectile one tick; returns false when it hit something.
  bool step(const GameSnapshot& snap, Sim& s, float gravity, float drag, Vec3* hitEnt) {
    Vec3 prev = s.pos;
    s.pos = s.pos + s.vel;
    s.vel.y -= gravity;
    s.vel = s.vel * drag;
    // entity hit?
    for (auto& e : snap.entities) {
      if (e.kind != EntKind::Player || e.dead || !isEnemyOf(snap, e, true)) continue;
      Box3 b = entBox(e, 0.1f);
      if (s.pos.x >= b.mn.x && s.pos.x <= b.mx.x && s.pos.y >= b.mn.y && s.pos.y <= b.mx.y &&
          s.pos.z >= b.mn.z && s.pos.z <= b.mx.z) {
        if (hitEnt) *hitEnt = e.pos;
        return false;
      }
    }
    (void)prev;
    if (Game* g = client().game()) {
      if (g->blockAt(s.pos)) return false;
    }
    return true;
  }

  void drawArc(Module& m, const GameSnapshot& snap, DrawList& dl, const Sim& start,
               float gravity, float drag, bool isBow) {
    Sim s = start;
    std::vector<Vec2> pts;
    Vec2 hitEntScr; bool hitEnt = false;
    Vec2 hitBlockScr; bool hitBlock = false;
    int maxTicks = 120;
    for (int t = 0; t < maxTicks && (int)pts.size() < 200; t++) {
      Vec3 entHit;
      bool live = step(snap, s, gravity, drag, &entHit);
      Vec2 sp;
      if (w2s(snap, s.pos, sp)) pts.push_back(sp);
      if (!live) {
        if (entHit.x != 0.f || entHit.y != 0.f || entHit.z != 0.f) {
          hitEnt = w2s(snap, entHit, hitEntScr) ? true : hitEnt;
        } else {
          hitBlock = w2s(snap, s.pos, hitBlockScr) ? true : hitBlock;
        }
        break;
      }
    }
    uint32_t c0 = m.cval("trajectories-close-color");
    uint32_t c1 = m.cval("trajectories-far-color");
    if (isBow) c0 = m.cval("trajectories-bow-color");
    for (size_t i = 1; i < pts.size(); i++) {
      uint32_t c = lerpColor(c0, c1, (float)i / (float)std::max(1, (int)pts.size()));
      dl.line(pts[i - 1], pts[i], c, 1.6f);
    }
    // hit markers
    if (hitEnt && m.bval("trajectories-show-entity-hit"))
      dl.circleFilled(hitEntScr, 6.f, withAlpha(theme::RED, 0x60), theme::RED, 16);
    if (hitBlock && m.bval("trajectories-show-block-hit")) {
      if (m.enumVal("trajectories-indicator-type") == "Circle")
        dl.circleFilled(hitBlockScr, 5.f, withAlpha(theme::ACCENT, 0x60), theme::ACCENT, 16);
      else {
        dl.rectOutline(Vec2(hitBlockScr.x - 5.f, hitBlockScr.y - 5.f),
                      Vec2(hitBlockScr.x + 5.f, hitBlockScr.y + 5.f), theme::ACCENT, 1.5f, 2.f);
      }
    }
  }

  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    Vec3 look = mcLookDir(snap.self.yaw, snap.self.pitch);

    // bow charge tracking
    bool holding = holdingBow(snap);
    bool usingBow = holding && snap.self.usingItem;
    if (usingBow && !pulling_) { pulling_ = true; pullStartMs_ = nowMs(); }
    if (!usingBow) pulling_ = false;

    if (holding && (usingBow || m.bval("trajectories-always-show-bow"))) {
      float power = 1.f;
      if (usingBow) power = std::min(1.f, (nowMs() - pullStartMs_) / 1000.f);
      if (power > 0.05f) {
        Sim s{snap.self.eye, look * (3.f * power)};
        drawArc(m, snap, dl, s, 0.05f, 0.99f, true);
      }
    } else if (contains(snap.self.heldName, "ender_pearl")) {
      Sim s{snap.self.eye, look * 1.5f};
      drawArc(m, snap, dl, s, 0.03f, 0.99f, false);
    } else if (contains(snap.self.heldName, "snowball") || contains(snap.self.heldName, "egg")) {
      Sim s{snap.self.eye, look * 1.5f};
      drawArc(m, snap, dl, s, 0.03f, 0.99f, false);
    } else if (contains(snap.self.heldName, "potion")) {
      Sim s{snap.self.eye, look * 0.5f};
      drawArc(m, snap, dl, s, 0.05f, 0.99f, false);
    } else if (contains(snap.self.heldName, "fire_charge")) {
      Sim s{snap.self.eye, look * 1.1f};
      drawArc(m, snap, dl, s, 0.f, 1.f, false);
    }

    // in-flight projectiles
    for (auto& e : snap.entities) {
      if (e.dead) continue;
      bool arrow = e.kind == EntKind::Projectile && contains(e.typeName, "arrow");
      bool fireball = e.kind == EntKind::Fireball;
      if (arrow && !m.bval("trajectories-show-arrows")) continue;
      if (fireball && !m.bval("trajectories-show-fireballs")) continue;
      if (!arrow && !fireball) continue;
      Vec3 vel = e.pos - e.prevPos;
      if (vel.length() < 0.01f) continue;
      Sim s{e.pos, vel * 20.f}; // per-frame -> per-tick velocity
      drawArc(m, snap, dl, s, arrow ? 0.05f : 0.f, 0.99f, false);
    }
  }
};
REGISTER_BEHAVIOR(TrajectoriesB, "trajectories");
} // namespace

// ================================================================ Block ESP
namespace {
struct BlockEspB : Behavior {
  struct Entry { Box3 box; uint32_t color; };
  struct Section { BlockScanSection location; float distance; };
  struct Candidate {
    Vec3 cell;
    float distance;
    bool operator<(const Candidate& other) const { return distance < other.distance; }
  };
  static constexpr size_t maxResults = 400;
  static constexpr int sectionsPerTick = 8;
  std::vector<Entry> found_;
  std::vector<Section> sections_;
  std::vector<Vec3> cells_;
  std::priority_queue<Candidate> nearest_;
  BlockScanTargets targets_;
  Vec3 center_;
  uint64_t world_ = 0, nextScan_ = 0;
  size_t section_ = 0, cell_ = 0;
  int radius_ = 0, top_ = 0;
  bool requireAir_ = false;

  static BlockScanTargets targets(const Module& m) {
    BlockScanTargets out;
    auto add = [&](const char* key, uint32_t color, std::initializer_list<const char*> blocks) {
      if (m.bval(key)) for (auto name : blocks) out.emplace(name, color);
    };
    auto ore = [&](const char* key, uint32_t color, std::string name) {
      if (m.bval(key)) {
        out.emplace(name, color);
        out.emplace("deepslate_" + name, color);
      }
    };
    ore("block-esp-diamond", 0xFF55E0FFu, "diamond_ore");
    ore("block-esp-emerald", 0xFF55E07Fu, "emerald_ore");
    ore("block-esp-coal", 0xFF737373u, "coal_ore");
    ore("block-esp-iron", 0xFFE8E6E3u, "iron_ore");
    ore("block-esp-copper", 0xFFCF9065u, "copper_ore");
    ore("block-esp-gold", 0xFFFFE066u, "gold_ore");
    ore("block-esp-redstone", 0xFFFF5C5Cu, "redstone_ore");
    ore("block-esp-lapis", 0xFF5588FFu, "lapis_ore");
    add("block-esp-ancient-debris", 0xFFB87133u, {"ancient_debris", "netherite_block"});
    add("block-esp-obsidian", 0xFF9510ACu, {"obsidian"});
    add("block-esp-quartz", 0xFFE8E6E3u, {"nether_quartz_ore"});
    add("block-esp-nether-gold", 0xFFFFE066u, {"nether_gold_ore"});
    add("block-esp-gilded", 0xFFD6A937u, {"gilded_blackstone"});
    add("block-esp-raw-blocks", 0xFFD4A1B1u, {"raw_iron_block", "raw_copper_block", "raw_gold_block"});
    add("block-esp-spawners", 0xFF9A96A0u, {"spawner"});
    add("block-esp-tnt", 0xFFFF7251u, {"tnt"});
    add("block-esp-anchor", 0xFFE87CC9u, {"respawn_anchor"});
    add("block-esp-portal", 0xFFC083FCu, {"nether_portal"});
    add("block-esp-portal", 0xFF6386F1u, {"end_portal", "end_portal_frame"});
    if (m.bval("block-esp-beds"))
      for (const auto& bed : kBedBlocks) out.emplace(bed, 0xFFFF5C5Cu);
    if (m.bval("block-esp-chests")) {
      add("block-esp-targets-chests", m.cval("block-esp-chests-color"), {"chest"});
      add("block-esp-targets-trapped-chests", m.cval("block-esp-trapped-chests-color"), {"trapped_chest"});
      add("block-esp-targets-ender-chests", m.cval("block-esp-ender-chests-color"), {"ender_chest"});
    }
    add("block-esp-targets-shulker-boxes", m.cval("block-esp-shulkers-color"), {"shulker_box"});
    if (m.bval("block-esp-targets-shulker-boxes"))
      for (const auto& bed : kBedBlocks) out.emplace(bed.substr(0, bed.size() - 4) + "_shulker_box", m.cval("block-esp-shulkers-color"));
    add("block-esp-targets-barrels", m.cval("block-esp-barrels-color"), {"barrel"});
    add("block-esp-targets-hoppers", m.cval("block-esp-hoppers-color"), {"hopper"});
    add("block-esp-targets-dispensers", m.cval("block-esp-dispensers-color"), {"dispenser"});
    add("block-esp-targets-droppers", m.cval("block-esp-droppers-color"), {"dropper"});
    add("block-esp-targets-furnaces", m.cval("block-esp-furnaces-color"), {"furnace", "blast_furnace", "smoker"});
    add("block-esp-targets-brewing-stands", m.cval("block-esp-brewing-stands-color"), {"brewing_stand"});
    std::istringstream custom(m.sval("block-esp-custom"));
    for (std::string name; std::getline(custom, name, ',');) {
      auto start = name.find_first_not_of(" \t\r\n");
      if (start == std::string::npos) continue;
      name = name.substr(start, name.find_last_not_of(" \t\r\n") - start + 1);
      for (auto& ch : name) ch = char(std::tolower(static_cast<unsigned char>(ch)));
      if (name.compare(0, 10, "minecraft:") == 0) name.erase(0, 10);
      if (!name.empty()) out.emplace(std::move(name), 0xFFE2E8B0u);
    }
    bool customColor = m.bval("block-esp-custom-color");
    for (auto& target : out)
      target.second = (customColor ? m.cval("block-esp-color") : target.second) | 0xFF000000u;
    return out;
  }

  void clear() {
    found_.clear();
    sections_.clear();
    cells_.clear();
    nearest_ = {};
    section_ = cell_ = 0;
    nextScan_ = 0;
  }

  void onDisable(Module&) override { clear(); }

  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) return;
    uint64_t world = snap.inGame ? game.activityWorld() : 0;
    if (!snap.inGame || world != world_) {
      clear();
      world_ = world;
    }
  }

  void publish(Game& game, std::priority_queue<Candidate> candidates) {
    found_.clear();
    while (!candidates.empty()) {
      Entry entry{};
      if (game.blockScanBox(candidates.top().cell, targets_, entry.box, entry.color)) found_.push_back(entry);
      candidates.pop();
    }
  }

  void tick(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!snap.inGame) return;
    int radius = int(std::clamp(m.fval("block-esp-range"), 1.f, 128.f));
    int top = int(std::clamp(m.fval("block-esp-max-y"), -64.f, 320.f));
    if (top == 320) top = 2048;
    auto nextTargets = targets(m);
    bool requireAir = m.bval("block-esp-require-air");
    if (radius != radius_ || top != top_ || requireAir != requireAir_ || nextTargets != targets_) {
      clear();
      radius_ = radius;
      top_ = top;
      requireAir_ = requireAir;
      targets_ = std::move(nextTargets);
    }
    if (targets_.empty()) return;
    if (center_.distToSqr(snap.self.pos) > 16.f * 16.f) clear();
    const uint64_t now = snap.time;
    const float radiusSq = float(radius_ * radius_);
    if (sections_.empty()) {
      if (now < nextScan_) return;
      center_ = snap.self.pos;
      std::vector<BlockScanSection> nearby;
      game.blockScanSections(center_, radius_, nearby);
      for (auto section : nearby) {
        Vec3 min(float(section.chunk.x * 16), float(section.y * 16), float(section.chunk.z * 16));
        if (min.y > top_) continue;
        Vec3 closest(std::clamp(center_.x, min.x, min.x + 16), std::clamp(center_.y, min.y, min.y + 16),
                     std::clamp(center_.z, min.z, min.z + 16));
        float distance = center_.distToSqr(closest);
        if (distance <= radiusSq) sections_.push_back({section, distance});
      }
      std::sort(sections_.begin(), sections_.end(), [](const Section& a, const Section& b) { return a.distance < b.distance; });
    }

    int sectionsLeft = sectionsPerTick, exposureChecksLeft = 128;
    for (;;) {
      if (cell_ == cells_.size()) {
        if (section_ == sections_.size() || sectionsLeft == 0) break;
        const Section& section = sections_[section_++];
        if (nearest_.size() == maxResults && section.distance > nearest_.top().distance) {
          section_ = sections_.size();
          break;
        }
        --sectionsLeft;
        game.scanBlockSection(section.location, targets_, cells_);
        cell_ = 0;
        continue;
      }
      const Vec3 cell = cells_[cell_];
      float distance = center_.distToSqr(cell + Vec3(0.5f, 0.5f, 0.5f));
      if (cell.y > top_ || distance > radiusSq || (nearest_.size() == maxResults && distance >= nearest_.top().distance)) {
        ++cell_;
        continue;
      }
      if (requireAir_ && exposureChecksLeft == 0) break;
      ++cell_;
      if (requireAir_) {
        --exposureChecksLeft;
        static const Vec3 neighbors[] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
        if (std::all_of(std::begin(neighbors), std::end(neighbors), [&](Vec3 offset) { return game.blockAt(cell + offset); }))
          continue;
      }
      if (nearest_.size() == maxResults) nearest_.pop();
      nearest_.push({cell, distance});
    }
    if (section_ != sections_.size() || cell_ != cells_.size()) {
      if (found_.empty() && !nearest_.empty()) publish(game, nearest_);
      return;
    }
    publish(game, std::move(nearest_));
    nearest_ = {};
    section_ = cell_ = 0;
    sections_.clear();
    cells_.clear();
    nextScan_ = now + 700;
  }

  static void fillBox(const GameSnapshot& snap, const Box3& box, DrawList& dl, uint32_t color) {
    Vec2 projected[8];
    bool visible[8];
    auto camera = snap.camera();
    for (int i = 0; i < 8; ++i) {
      Vec3 p(i & 1 ? box.mx.x : box.mn.x, i & 2 ? box.mx.y : box.mn.y, i & 4 ? box.mx.z : box.mn.z);
      visible[i] = camera.worldToScreen(p, projected[i]) && std::abs(projected[i].x) < 100000 && std::abs(projected[i].y) < 100000;
    }
    auto face = [&](int a, int b, int c, int d) {
      if (!visible[a] || !visible[b] || !visible[c] || !visible[d]) return;
      dl.triangleFilled(projected[a], projected[b], projected[c], color);
      dl.triangleFilled(projected[a], projected[c], projected[d], color);
    };
    if (camera.eye.x < box.mn.x) face(0, 2, 6, 4);
    if (camera.eye.x > box.mx.x) face(1, 5, 7, 3);
    if (camera.eye.y < box.mn.y) face(0, 4, 5, 1);
    if (camera.eye.y > box.mx.y) face(2, 3, 7, 6);
    if (camera.eye.z < box.mn.z) face(0, 1, 3, 2);
    if (camera.eye.z > box.mx.z) face(4, 6, 7, 5);
  }

  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load() || !snap.inGame || found_.empty()) return;
    int style = m.ival("block-esp-style");
    float width = m.fval("block-esp-thickness");
    auto alpha = uint8_t(std::clamp(m.fval("block-esp-fill-opacity"), 0.05f, 0.6f) * 255);
    bool tracers = m.bval("block-esp-tracers");
    auto camera = snap.camera();
    Vec2 crosshair(camera.screenW * .5f, camera.screenH * .5f);
    for (const auto& entry : found_) {
      if (style != 1 && dl.triangleFilled) fillBox(snap, entry.box, dl, withAlpha(entry.color, alpha));
      if (style != 0) drawBox3D(dl, snap, entry.box, entry.color, width);
      Vec2 at;
      if (tracers && camera.worldToScreen((entry.box.mn + entry.box.mx) * 0.5f, at) &&
          std::abs(at.x) < 100000 && std::abs(at.y) < 100000)
        dl.line(crosshair, at, entry.color, width);
    }
  }
};
REGISTER_BEHAVIOR(BlockEspB, "block-esp");
} // namespace

// ================================================================ Radar
namespace {
struct RadarB : Behavior {
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load() || !hudbox::shown(m)) return;
    if (!snap.inGame) return;
    float scale = m.fval("radar-scale");
    float radius = 80.f * scale;
    Vec2 corner = hudbox::place(m, snap, radius * 2.f, radius * 2.f, 24.f, (float)snap.windowH - 24.f - radius * 2.f);
    Vec2 center(corner.x + radius, corner.y + radius);

    float yaw = snap.cameraYaw * 0.017453292f; // radar rotates with the view
    float dist = std::max(1.f, m.fval("radar-distance"));
    std::string type = m.enumVal("radar-target-type");

    dl.circleFilled(center, radius, 0x55111111u, 0xCC232323u, 40);
    dl.line(Vec2(center.x - radius, center.y), Vec2(center.x + radius, center.y), 0x33E8E6E3u, 1.f);
    dl.line(Vec2(center.x, center.y - radius), Vec2(center.x, center.y + radius), 0x33E8E6E3u, 1.f);

    for (auto& e : snap.entities) {
      if (e.dead) continue;
      bool isFireball = e.kind == EntKind::Fireball;
      if (isFireball && !m.bval("radar-fireballs")) continue;
      if (!isFireball && !targetMatch(e, type)) continue;
      if (e.kind == EntKind::Player && !entityShown(snap, e, true)) continue;

      Vec3 rel = e.pos - snap.self.pos;
      float d = std::sqrt(rel.x * rel.x + rel.z * rel.z);
      if (d > dist) continue;
      // rotate into view space (forward = up)
      float ang = std::atan2(rel.x, -rel.z) - yaw;
      float rx = std::sin(ang) * (d / dist) * radius;
      float ry = -std::cos(ang) * (d / dist) * radius;
      Vec2 p = center + Vec2(rx, ry);
      if ((p - center).length() > radius - 3.f) {
        Vec2 dir = (p - center).normalized();
        p = center + dir * (radius - 4.f);
      }
      uint32_t col = isFireball ? theme::RED : entityColor(snap, e, m.bval("radar-enemy-color") ? theme::ACCENT : 0);
      dl.circleFilled(p, isFireball ? 3.f : (e.kind == EntKind::Player ? 4.f : 3.f), col, col, 10);
    }
    // self marker (triangle pointing up)
    dl.circleFilled(center, 3.5f, theme::ACCENT, theme::ACCENT, 8);
  }
};
REGISTER_BEHAVIOR(RadarB, "radar");
} // namespace

// ================================================================ Freelook
namespace {
struct FreelookB : Behavior {
  KeyEdge key_;
  bool active_ = false;
  float baseYaw_ = 0, basePitch_ = 0;
  void onEnable(Module&) override {
    client().setModuleEnabled(client().mm().byId("freecam"), false);
  }
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { end(game); return; }
    if (!snap.inGame || snap.onScreen || client().gameplayPaused()) { end(game); return; }
    int k = m.kval("freelook-key");
    bool held = k != 0 && key_.held(k);
    if (!held) { end(game); return; }

    if (!active_) {
      active_ = true;
      baseYaw_ = snap.self.yaw;      // remember where we were walking
      basePitch_ = snap.self.pitch;
    }
    // keep the body walking the pre-freelook direction while the eyes wander
    bool anyWasd = client().keyDown(keys::K_W) || client().keyDown(keys::K_A) ||
                   client().keyDown(keys::K_S) || client().keyDown(keys::K_D);
    if (anyWasd) driveKeys(game, snap, baseYaw_);
    if (m.bval("freelook-restrict-pitch")) {
      float p = snap.self.pitch;
      if (p > 89.f || p < -89.f) rot::write(snap.self.yaw, std::max(-89.f, std::min(89.f, p)), rot::Prio::Camera);
    }
    // view-clip / distance are camera-side flourishes; the view follows the player here.
  }
  void end(Game& game) {
    if (!active_) return;
    active_ = false;
    releaseDriveKeys(game);
    rot::snap(baseYaw_, basePitch_); // snap back like classic freelook (one-shot, beats any aim)
  }
  void onDisable(Module&) override { if (Game* g = client().game()) end(*g); }
};
REGISTER_BEHAVIOR(FreelookB, "freelook");
} // namespace

// ================================================================ Target Indicator
namespace {
struct TargetIndicatorB : Behavior {
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    if (!m.bval("target-indicator-show-indicator")) return;
    if (!snap.inGame) return;
    // the shared combat target (what aim/aura/strafe agree on), then whoever just
    // hit us, else the best target under the crosshair
    const EntityInfo* t = tgt::primary(snap);
    if (!t) t = tgt::attacker(snap);
    if (!t)
      t = bestTarget(snap, "Players", reachLimit() + 1.f, 60.f, true);
    if (!t) return;

    Vec3 p = aimPoint(snap, *t, true);
    Vec2 sp;
    if (!w2s(snap, p, sp)) return;
    float pulse = std::sin((float)(nowMs() % 600) / 600.f * 6.2831853f) * 3.f;
    uint32_t col = m.bval("target-indicator-override-visual-colors") ? theme::ACCENT : theme::RED;
    if (m.enumVal("target-indicator-type") == "Ring") {
      dl.circle(sp, 18.f + pulse, col, 28, 1.6f);
      dl.circle(sp, 13.f - pulse * 0.5f, withAlpha(col, 0x80), 24, 1.f);
    } else {
      dl.circleFilled(sp, 10.f, withAlpha(col, 0x40), col, 24);
    }
  }
};
REGISTER_BEHAVIOR(TargetIndicatorB, "target-indicator");
} // namespace

// ================================================================ Chat
namespace {
struct ChatB : Behavior {
  KeyEdge key_;
  size_t seen_ = 0;
  bool openPulse_ = false;
  void onEnable(Module&) override { if (Game* g = client().game()) g->setChatVisible(false); }
  void onDisable(Module&) override { if (Game* g = client().game()) g->setChatVisible(true); }

  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) return;
    // notify on new lines
    if (m.bval("chat-notifications") && snap.chat.size() > seen_) {
      for (size_t i = seen_; i < snap.chat.size(); i++)
        if (!snap.chat[i].text.empty()) client().notify(snap.chat[i].text, theme::ACCENT, 4.f);
    }
    seen_ = snap.chat.size();

    // chat key pulses the vanilla chat mapping (opens the input)
    int k = m.kval("chat-key");
    if (!k) k = keys::K_T;
    if (key_.pressed(k) && !snap.onScreen) {
      game.setKey(keys::K_T, true);
      openPulse_ = true;
    }
    if (openPulse_ && !client().keyDown(k)) { // release after the game registers it
      game.setKey(keys::K_T, false);
      openPulse_ = false;
    }
  }

  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    float scale = m.fval("chat-scale");
    float tsize = 15.f * m.fval("chat-text-size") * scale;
    float lh = tsize + 3.f;
    bool right = m.enumVal("chat-position") == "Right";

    uint64_t now = nowMs();
    int n = std::min((int)snap.chat.size(), 12);
    float y = (float)snap.windowH - 40.f - lh;
    for (int i = 0; i < n; i++) {
      const ChatLine& line = snap.chat[snap.chat.size() - n + i];
      float age = (float)(now - line.addedTime) / 1000.f;
      float alpha = age > 8.f ? std::max(0.f, 1.f - (age - 8.f) / 2.f) : 1.f;
      if (alpha <= 0.f) continue;
      Vec2 ts = dl.textSize(line.text, tsize);
      float x = right ? (float)snap.windowW - 16.f - ts.x : 14.f;
      Vec2 tl(x, y);
      dl.rectFilled(Vec2(tl.x - 6.f, tl.y - 2.f), Vec2(tl.x + ts.x + 6.f, tl.y + lh - 2.f), withAlpha(0xAA111111u, (uint32_t)(0xAA * alpha)), 4.f);
      dl.text(tl, line.text, withAlpha(theme::TEXT, (uint32_t)(0xFF * alpha)), tsize);
      y -= lh;
    }
  }
};
REGISTER_BEHAVIOR(ChatB, "chat");
} // namespace

// ================================================================ Player ESP
namespace {
struct PlayerEspB : Behavior {
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    float maxDist = chunkRange(m.fval("player-esp-range"));
    bool invisibles = m.bval("player-esp-invisibles");
    bool boxOn = m.bval("player-esp-box");
    std::string mode = m.enumVal("player-esp-box-mode");
    float th = m.fval("player-esp-box-thickness");
    float round = m.fval("player-esp-box-rounding");

    for (auto& e : snap.entities) {
      if (!entityShown(snap, e, invisibles)) continue;
      Vec3 p = effPos(snap, e);
      if (snap.self.pos.distTo(p) > maxDist) continue;
      uint32_t col = entityColor(snap, e, m.bval("player-esp-box-color") ? theme::ACCENT : 0);
      Box3 b = entBox(e, 0.f);

      if (boxOn) {
        if (mode == "3D outline") {
          drawBox3D(dl, snap, b, col, th);
        } else {
          Vec2 tl, br;
          if (!projBox(snap, b, tl, br)) continue;
          float w = br.x - tl.x, h = br.y - tl.y;
          float r = round * std::min(w, h) * 0.5f;
          if (mode == "2D fill") dl.rectFilled(tl, br, withAlpha(col, 0x30), r);
          else if (mode == "3D fill") dl.rectFilled(tl, br, withAlpha(col, 0x26), r);
          else dl.rectOutline(tl, br, col, th, r); // 2D outline
        }
      }

      // health bar along the right edge of the 2D hull
      if (m.bval("player-esp-health-bar")) {
        Vec2 tl, br;
        if (projBox(snap, b, tl, br)) {
          float h = br.y - tl.y;
          float frac = std::max(0.f, std::min(1.f, e.health / std::max(1.f, e.maxHealth)));
          dl.rectFilled(Vec2(br.x + 3.f, tl.y), Vec2(br.x + 7.f, br.y), 0x99000000u, 2.f);
          uint32_t hc = lerpColor(theme::RED, theme::GREEN, frac);
          dl.rectFilled(Vec2(br.x + 3.f, br.y - h * frac), Vec2(br.x + 7.f, br.y), hc, 2.f);
        }
      }

      // skeleton: stick figure in the 2D hull
      if (m.bval("player-esp-skeleton")) {
        Vec2 tl, br;
        if (projBox(snap, b, tl, br)) {
          float w = br.x - tl.x, h = br.y - tl.y;
          Vec2 headC(tl.x + w * 0.5f, tl.y + h * 0.13f);
          dl.circle(headC, h * 0.09f, col, 14, 1.2f);
          Vec2 neck(tl.x + w * 0.5f, tl.y + h * 0.22f);
          Vec2 hip(tl.x + w * 0.5f, tl.y + h * 0.52f);
          dl.line(neck, hip, col, 1.2f);
          Vec2 sh(neck.x, neck.y);
          float swing = std::sin(nowMs() * 0.008f) * w * 0.12f;
          dl.line(sh, Vec2(sh.x - w * 0.22f + swing, hip.y - h * 0.05f), col, 1.f);
          dl.line(sh, Vec2(sh.x + w * 0.22f - swing, hip.y - h * 0.05f), col, 1.f);
          dl.line(hip, Vec2(hip.x - w * 0.16f + swing, br.y), col, 1.f);
          dl.line(hip, Vec2(hip.x + w * 0.16f - swing, br.y), col, 1.f);
        }
      }

      // name + health text on top of the box
      {
        Vec2 tl, br;
        if (projBox(snap, b, tl, br)) {
          std::string t = e.name;
          if (m.bval("player-esp-show-armour")) t += " " + std::to_string((int)e.armor);
          Vec2 ts = dl.textSize(t, 12.f);
          dl.rectFilled(Vec2(tl.x - 2.f, tl.y - ts.y - 6.f), Vec2(tl.x + ts.x + 2.f, tl.y - 3.f), 0xAA111111u, 3.f);
          dl.text(Vec2(tl.x, tl.y - ts.y - 5.f), t, col, 12.f);
        }
      }
    }
  }
};
REGISTER_BEHAVIOR(PlayerEspB, "player-esp");
} // namespace

// ================================================================ Chams
namespace {
struct ChamsB : Behavior {
  bool visible(Game& game, const GameSnapshot& snap, const EntityInfo& e) {
    Vec3 to = effPos(snap, e) + Vec3(0, e.size.y * 0.5f, 0);
    for (int i = 1; i <= 4; i++) {
      Vec3 p = snap.self.eye + (to - snap.self.eye) * (i / 5.f);
      if (game.blockAt(p)) return false;
    }
    return true;
  }
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    Game* g = client().game();
    if (!g) return;
    bool through = m.bval("chams-through-blocks");
    bool colored = m.bval("chams-colored-models");
    for (auto& e : snap.entities) {
      if (!entityShown(snap, e, true)) continue;
      if (!through && !visible(*g, snap, e)) continue;
      uint32_t col = colored ? entityColor(snap, e, m.bval("chams-enemy-color") ? theme::ACCENT : 0) : theme::WHITE;
      Box3 b = entBox(e, 0.f);
      Vec2 tl, br;
      if (!projBox(snap, b, tl, br)) continue;
      dl.rectFilled(tl, br, withAlpha(col, 0x50), 4.f);
      dl.rectOutline(tl, br, withAlpha(col, 0xC0), 1.2f, 4.f);
    }
  }
};
REGISTER_BEHAVIOR(ChamsB, "chams");
} // namespace

// ================================================================ Fireballs
namespace {
struct FireballsB : Behavior {
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    uint32_t col = m.cval("fireballs-color");
    float scale = m.fval("fireballs-scale");
    bool arrow = m.enumVal("fireballs-mode") == "Arrow";
    Vec2 c((float)snap.windowW * 0.5f, (float)snap.windowH * 0.5f);

    for (auto& e : snap.entities) {
      if (e.dead || e.kind != EntKind::Fireball) continue;
      float d = distTo(snap, e);
      Vec3 vel = e.pos - e.prevPos;
      Vec3 toUs = (snap.self.pos - e.pos).normalized();
      bool incoming = vel.length() < 0.02f || vel.normalized().dot(toUs) > 0.3f;

      Vec2 sp;
      bool on = w2s(snap, e.pos, sp);
      if (!on || sp.x < 0 || sp.y < 0 || sp.x > snap.windowW || sp.y > snap.windowH) {
        // off screen: clamp the marker to the screen edge, pointing outward
        Vec2 dir = on ? (sp - c) : Vec2(sp.x - c.x, sp.y - c.y);
        if (dir.length() < 0.01f) dir = Vec2(0, -1);
        dir = dir.normalized();
        sp = c + dir * (std::min(c.x, c.y) * 0.85f);
      }
      float s = (10.f + scale * 14.f);
      if (arrow) {
        Vec2 dir = (sp - c);
        dir = dir.length() > 0.01f ? dir.normalized() : Vec2(0, -1);
        Vec2 tip = sp + dir * s;
        Vec2 left = sp + Vec2(-dir.y, dir.x) * s * 0.5f;
        Vec2 right = sp + Vec2(dir.y, -dir.x) * s * 0.5f;
        dl.line(tip, left, col, 2.f);
        dl.line(tip, right, col, 2.f);
        dl.line(left, right, col, 2.f);
      } else {
        dl.circleFilled(sp, s * 0.5f, withAlpha(col, 0x50), col, 20);
      }
      if (m.bval("fireballs-warning-text") && incoming && d < 12.f) {
        dl.text(Vec2(sp.x - 24.f, sp.y - s - 16.f), "Fireball!", col, 15.f);
      }
    }
  }
};
REGISTER_BEHAVIOR(FireballsB, "fireballs");
} // namespace

// ================================================================ Item ESP
namespace {
struct ItemEspB : Behavior {
  bool wantItem(const Module& m, const std::string& name) {
    if (m.bval("item-esp-emeralds") && contains(name, "emerald")) return true;
    if (m.bval("item-esp-diamonds") && contains(name, "diamond")) return true;
    if (m.bval("item-esp-gold-ingots") && contains(name, "gold_ingot")) return true;
    if (m.bval("item-esp-iron-ingots") && contains(name, "iron_ingot")) return true;
    if (m.bval("item-esp-golden-apples") && contains(name, "golden_apple")) return true;
    if (m.bval("item-esp-weapons") && (contains(name, "sword") || contains(name, "axe"))) return true;
    return false;
  }
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    float maxDist = chunkRange(m.fval("item-esp-range"));
    bool fill = m.enumVal("item-esp-mode") == "Fill";
    uint32_t col = theme::ACCENT;
    for (auto& e : snap.items) {
      if (e.dead) continue;
      if (!wantItem(m, e.typeName.empty() ? e.name : e.typeName)) continue;
      if (snap.self.pos.distTo(e.pos) > maxDist) continue;
      Box3 b{Vec3(e.pos.x - 0.2f, e.pos.y - 0.2f, e.pos.z - 0.2f),
             Vec3(e.pos.x + 0.2f, e.pos.y + 0.2f, e.pos.z + 0.2f)};
      Vec2 tl, br;
      if (!projBox(snap, b, tl, br)) continue;
      if (fill) dl.rectFilled(tl, br, withAlpha(col, 0x30), 2.f);
      else dl.rectOutline(tl, br, col, 1.2f, 2.f);
      std::string label = e.name;
      if (m.bval("item-esp-show-stack-size") && e.stackCount > 1)
        label += " x" + std::to_string(e.stackCount);
      dl.text(Vec2(tl.x, tl.y - 15.f), label, theme::TEXT, 12.f);
    }
  }
};
REGISTER_BEHAVIOR(ItemEspB, "item-esp");
} // namespace

// ================================================================ Bed Plates
namespace {
struct BedPlatesB : Behavior {
  // tiny incremental bed scanner (same pattern as block-esp, beds only)
  std::vector<Vec3> beds_;
  Vec3 origin_{1e9f, 1e9f, 1e9f};
  int cursor_ = 0, total_ = 0;
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { beds_.clear(); return; }
    if (!snap.inGame) return;
    Vec3 origin(std::floor(snap.self.pos.x), std::floor(snap.self.pos.y), std::floor(snap.self.pos.z));
    if ((origin - origin_).length() > 0.5f) { origin_ = origin; cursor_ = 0; beds_.clear(); }
    int range = 10; // plates only matter nearby
    int side = range * 2 + 1;
    total_ = side * side * side;
    int budget = 1200;
    while (budget-- > 0 && cursor_ < total_) {
      int c = cursor_++;
      int yy = c / (side * side), rem = c % (side * side);
      int zz = rem / side, xx = rem % side;
      Vec3 cell(origin.x + xx - range, origin.y + yy - range, origin.z + zz - range);
      if (game.blockIndexAt(Vec3(cell.x + 0.5f, cell.y + 0.5f, cell.z + 0.5f), kBedBlocks) >= 0)
        beds_.push_back(cell);
      if (beds_.size() > 256) break;
    }
  }
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    for (auto& cell : beds_) {
      Box3 b{cell, Vec3(cell.x + 1.f, cell.y + 0.6f, cell.z + 1.f)};
      Vec2 tl, br;
      if (!projBox(snap, b, tl, br)) continue;
      dl.rectFilled(tl, br, 0x33FF5C5Cu, 2.f);
      drawBox3D(dl, snap, b, 0xFFFF5C5Cu, 1.2f);
      // plate: highlighted floor under the bed
      Box3 floor{Vec3(cell.x - 0.1f, cell.y - 0.05f, cell.z - 0.1f),
                 Vec3(cell.x + 1.1f, cell.y, cell.z + 1.1f)};
      Vec2 ftl, fbr;
      if (projBox(snap, floor, ftl, fbr))
        dl.rectFilled(ftl, fbr, 0x269510ACu, 3.f);
    }
  }
};
REGISTER_BEHAVIOR(BedPlatesB, "bed-plates");
} // namespace

// ================================================================ Tracers
namespace {
struct TracersB : Behavior {
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    std::string mode = m.enumVal("tracers-mode");
    float maxDist = chunkRange(m.fval("tracers-range"));
    bool invisibles = m.bval("tracers-invisibles");
    bool offOnly = m.bval("tracers-off-screen-only");
    bool flash = m.bval("tracers-flash-in-range");
    bool distColor = m.bval("tracers-distance-color");
    float scale = m.fval("tracers-scale");
    Vec2 from = screenBottomCenter(snap);
    uint64_t now = nowMs();

    for (auto& e : snap.entities) {
      if (!entityShown(snap, e, invisibles)) continue;
      if (e.kind != EntKind::Player) continue;
      Vec3 p = effPos(snap, e) + Vec3(0, e.size.y * 0.5f, 0);
      float d = snap.self.pos.distTo(p);
      if (d > maxDist) continue;

      Vec2 sp;
      bool vis = w2s(snap, p, sp);
      bool onScreen = vis && sp.x >= 0 && sp.y >= 0 && sp.x <= (float)snap.windowW && sp.y <= (float)snap.windowH;
      if (offOnly && onScreen) continue;

      uint32_t col = entityColor(snap, e, m.bval("tracers-enemy-color") ? theme::ACCENT : 0);
      if (distColor) col = lerpColor(theme::RED, theme::GREEN, std::min(1.f, d / 40.f));
      if (flash && d < 6.f) {
        float t = std::sin((float)(now % 300) / 300.f * 6.2831853f) * 0.5f + 0.5f;
        col = lerpColor(col, theme::WHITE, t * 0.7f);
      }

      if (!vis) continue;
      if (mode == "Line") {
        dl.line(from, sp, withAlpha(col, 0xB0), 1.2f);
      } else if (mode == "Arrow") {
        Vec2 dir = sp - from;
        if (dir.length() > 40.f) dir = dir.normalized() * 40.f;
        Vec2 tip = from + dir;
        Vec2 perp(-dir.y, dir.x);
        float s = 8.f + scale * 8.f;
        Vec2 base = from + dir * 0.6f;
        dl.line(tip, base + perp * (s * 0.5f), col, 2.f);
        dl.line(tip, base - perp * (s * 0.5f), col, 2.f);
        dl.line(base + perp * (s * 0.5f), base - perp * (s * 0.5f), col, 1.f);
      } else { // Indicator
        dl.line(from, sp, withAlpha(col, 0x50), 1.f);
        dl.circleFilled(sp, 5.f + scale * 4.f, withAlpha(col, 0x50), col, 16);
      }
    }
  }
};
REGISTER_BEHAVIOR(TracersB, "tracers");
} // namespace

} // namespace grinch::bh
