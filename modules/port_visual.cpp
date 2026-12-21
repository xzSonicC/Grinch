// Ported the reference client behaviors: the visual modules (14). The reference's real
// renderers hook the Minecraft model / particle layers; a native overlay can't, so
// each effect is rebuilt as its clean 2D-screen equivalent (the overlay/JNI-only
// approximation every non-injected client uses). Mechanics that are pure render
// state (fog ramp, totem anim speed, hotbar bob) are noted at the site.
#include "modules/port_helpers.h"
#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>

namespace grinch::bh::pfx {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

namespace {

inline uint32_t withAlpha(uint32_t c, float a) {
  if (a < 0.f) a = 0.f;
  if (a > 1.f) a = 1.f;
  return (c & 0x00FFFFFFu) | ((uint32_t)(a * 255.f) << 24);
}
// Screen pixels per world block at `dist` (fov-based pinhole).
inline float focalLen(const GameSnapshot& s) {
  return (float)s.windowH * 0.5f / std::tan(s.fovY * 0.5f * 3.14159265f / 180.f);
}
inline void drawGroundCircle(DrawList& dl, const GameSnapshot& s, const Vec3& center, float radius,
                            uint32_t color, float thicknessPx, int segments = 24) {
  Vec2 prev{};
  bool have = false;
  for (int i = 0; i <= segments; i++) {
    float a = 6.2831853f * (float)i / (float)segments;
    Vec3 w(center.x + std::cos(a) * radius, center.y, center.z + std::sin(a) * radius);
    Vec2 p;
    if (w2s(s, w, p)) {
      if (have) dl.line(prev, p, color, thicknessPx);
      prev = p;
      have = true;
    } else have = false;
  }
}

// ------------------------------------------------------------- ore scanning (shared)
// the reference simulates veins from the seed; single-player lets us read the real
// blocks, which is strictly more accurate. Cost: a box cache refreshed ~1.5s.
inline int oreIndex(const std::string& n) { // order matches the settings list
  if (contains(n, "coal_ore")) return 0;
  if (contains(n, "copper_ore")) return 1;
  if (contains(n, "iron_ore")) return 2;
  if (contains(n, "lapis_ore")) return 3;
  if (contains(n, "redstone_ore")) return 4;
  if (contains(n, "gold_ore")) return 5;
  if (contains(n, "diamond_ore")) return 6;
  if (contains(n, "emerald_ore")) return 7;
  if (contains(n, "quartz_ore")) return 8;
  if (contains(n, "ancient_debris")) return 9;
  return -1;
}
inline uint32_t oreColor(int i) {
  static const uint32_t c[10] = {0xFF616262u, 0xFFFF7F50u, 0xFFD8AF93u, 0xFF2E5E9Eu, 0xFFFF3F3Fu,
                                 0xFFFFDD55u, 0xFF4AEDD9u, 0xFF17DD62u, 0xFFE5E4E2u, 0xFF8A6A4Fu};
  return c[i];
}
struct OreHit { Box3 box; uint32_t color; };
struct OreScanner {
  std::vector<OreHit> hits;
  uint64_t nextScan = 0;
  void scan(Game& g, const Vec3& pos, const bool gates[10]) {
    if (nowMs() < nextScan) return;
    nextScan = nowMs() + 1500 + (uint64_t)rng().irange(0, 500);
    hits.clear();
    Vec3 base = blockCoord(pos);
    for (int dy = -5; dy <= 5; dy++)
      for (int dx = -8; dx <= 8; dx++)
        for (int dz = -8; dz <= 8; dz++) {
          Vec3 b(base.x + (float)dx, base.y + (float)dy, base.z + (float)dz);
          std::string n = lower(g.blockNameAt(Vec3(b.x + 0.5f, b.y + 0.5f, b.z + 0.5f)));
          int idx = n.empty() ? -1 : oreIndex(n);
          if (idx < 0 || !gates[idx]) continue;
          hits.push_back({Box3{Vec3(b.x, b.y, b.z), Vec3(b.x + 1.f, b.y + 1.f, b.z + 1.f)}, oreColor(idx)});
        }
  }
  void draw(DrawList& dl, const GameSnapshot& s) const {
    for (auto& h : hits) {
      Vec3 c = (h.box.mn + h.box.mx) * 0.5f;
      float d = s.self.eye.distTo(c);
      if (d > 56.f) continue;
      drawBox3D(dl, s, h.box, withAlpha(h.color, 0.85f), 1.f);
    }
  }
};

} // namespace

// ==================================================================== Ambience
namespace {
struct AmbienceB : Behavior {
  // The vanilla fog ramp is a render-distance shader; the overlay equivalent is a
  // screen-edge vignette whose depth follows Start/End. Custom Time likewise
  // only repaints the sky (render layer).
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    float W = (float)s.windowW, H = (float)s.windowH;

    if (m.bval("ambience-fog")) {
      // vignette depth: fog "end" 200 = almost none, 0 = full screen
      float frac = 1.f - m.fval("ambience-end") / 200.f;
      if (frac < 0.05f) frac = 0.05f;
      if (frac > 0.45f) frac = 0.45f;
      uint32_t col = m.cval("ambience-color");
      int strips = 24;
      float maxT = H * frac;
      for (int i = 0; i < strips; i++) {
        float t = (float)i / (float)strips;      // 0 at the edge
        float a = 0.55f * (1.f - t) * (1.f - t);  // quadratic falloff
        float th = maxT / (float)strips;
        float y = t * maxT;
        dl.rectFilled(Vec2(0.f, y), Vec2(W, y + th + 1.f), withAlpha(col, a), 0.f);
        dl.rectFilled(Vec2(0.f, H - y - th - 1.f), Vec2(W, H - y), withAlpha(col, a), 0.f);
        dl.rectFilled(Vec2(y, 0.f), Vec2(y + th + 1.f, H), withAlpha(col, a), 0.f);
        dl.rectFilled(Vec2(W - y - th - 1.f, 0.f), Vec2(W - y, H), withAlpha(col, a), 0.f);
      }
    }
    if (m.bval("ambience-cover-horizon-band") && m.bval("ambience-fog")) {
      // the bright strip where sky meets fog: paint over it with the fog color
      float bandTop = H * 0.42f, bandH = H * 0.10f;
      uint32_t col = m.cval("ambience-color");
      dl.rectFilled(Vec2(0.f, bandTop), Vec2(W, bandTop + bandH), withAlpha(col, 0.35f), 0.f);
      dl.rectFilled(Vec2(0.f, bandTop - bandH * 0.4f), Vec2(W, bandTop), withAlpha(col, 0.15f), 0.f);
    }
    if (m.bval("ambience-sky")) {
      uint32_t col = m.cval("ambience-sky-color");
      float skyH = H * 0.35f;
      for (int i = 0; i < 3; i++) { // fade the dome into the world
        float a = 0.4f - 0.12f * (float)i;
        dl.rectFilled(Vec2(0.f, skyH * (float)i / 3.f), Vec2(W, skyH * (float)(i + 1) / 3.f), withAlpha(col, a), 0.f);
      }
    }
  }
};
REGISTER_BEHAVIOR(AmbienceB, "ambience");
} // namespace

// ==================================================================== Animations
namespace {
struct AnimationsB : Behavior {
  uint64_t bornAt_ = 0, lastSeen_ = 0;
  // vanilla's first-person swing is a model animation; the overlay renders the
  // classic "swipe" arc at the crosshair instead, one per fresh attack.
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    uint64_t at = combat().attackAtMs;
    if (at != lastSeen_ && nowMs() - at < 120) { bornAt_ = at; lastSeen_ = at; }
    if (!bornAt_) return;
    uint64_t total = m.bval("animations-slow") ? 400 : 200;
    float t = (float)(nowMs() - bornAt_) / (float)total;
    if (t < 0.f || t >= 1.f) return;

    float W = (float)s.windowW, H = (float)s.windowH;
    Vec2 c(W * 0.5f, H * 0.5f);
    float mode = m.fval("animations-mode"); // 1-3
    float R = mode >= 3.f ? 90.f : 64.f;
    float a0 = -1.2f, a1 = 1.2f; // radians of arc swept
    if (mode >= 2.f && mode < 3.f) { a0 = 1.2f; a1 = -1.2f; } // mode 2 mirrors
    float cur = a0 + (a1 - a0) * t;
    float trail = a0 + (a1 - a0) * (t < 0.3f ? 0.f : t - 0.3f);
    float mid = (cur + trail) * 0.5f;
    Vec2 p0(c.x + std::cos(trail - 1.5708f) * R, c.y + std::sin(trail - 1.5708f) * R);
    Vec2 p1(c.x + std::cos(cur - 1.5708f) * R, c.y + std::sin(cur - 1.5708f) * R);
    Vec2 pc(c.x + std::cos(mid - 1.5708f) * R * 1.25f, c.y + std::sin(mid - 1.5708f) * R * 1.25f);
    uint32_t col = theme::accentMix(t);
    dl.bezier(p0, pc, p1, withAlpha(col, 0.9f * (1.f - t)), mode >= 3.f ? 4.f : 3.f);
    dl.circle(Vec2(c.x, c.y), R, withAlpha(col, 0.25f * (1.f - t)), 32, 1.f);
  }
};
REGISTER_BEHAVIOR(AnimationsB, "animations");
} // namespace

// ==================================================================== Anti Resource Pack
namespace {
// SP never gets a server resource-pack prompt; the module exists for parity.
struct AntiResourcePackB : Behavior {};
REGISTER_BEHAVIOR(AntiResourcePackB, "anti-resource-pack");
} // namespace

// ==================================================================== Health Indicators
namespace {
struct HealthIndicatorsB : Behavior {
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    for (auto& e : s.entities) {
      if (e.kind != EntKind::Player || e.dead || !isEnemyOf(s, e, true)) continue;
      if (distTo(s, e) > 64.f) continue;
      Vec2 tl, br;
      if (!projBox(s, entBox(e, 0.f), tl, br)) continue;
      float hp = e.health + e.absorption;
      float frac = e.maxHealth > 0.f ? hp / e.maxHealth : 0.f;
      if (frac > 1.f) frac = 1.f;
      if (frac < 0.f) frac = 0.f;
      // bar above the head
      float w = br.x - tl.x;
      Vec2 barTl(tl.x, tl.y - 12.f), barBr(tl.x + w, tl.y - 8.f);
      dl.rectFilled(barTl, barBr, 0xC80F0F12u, 2.f);
      uint32_t col = frac > 0.5f ? theme::GREEN : (frac > 0.25f ? theme::YELLOW : theme::RED);
      dl.rectFilled(barTl, Vec2(barTl.x + w * frac, barBr.y), withAlpha(col, 0.85f), 2.f);
      // exact number centered over it
      std::string txt = std::to_string((int)(hp + 0.5f));
      Vec2 ts = dl.textSize(txt, 12.f);
      dl.text(Vec2(tl.x + w * 0.5f - ts.x * 0.5f, barTl.y - ts.y - 2.f), txt, 0xFFE8E6E3u, 12.f);
    }
  }
};
REGISTER_BEHAVIOR(HealthIndicatorsB, "health-indicators");
} // namespace

// ==================================================================== Hit Effect
namespace {
struct HitEffectB : Behavior {
  struct P { float x, y, vx, vy; uint64_t born; };
  std::vector<P> parts_;
  std::unordered_map<uint64_t, float> prevHp_;
  uint64_t lastSeen_ = 0, lastFrame_ = 0;

  void spawn(Vec2 c, int n, float speedScale) {
    for (int i = 0; i < n; i++) {
      float a = (float)(rng().next01() * 6.2831853);
      float sp = (90.f + (float)rng().next01() * 240.f) * speedScale;
      parts_.push_back({c.x, c.y, std::cos(a) * sp, std::sin(a) * sp - 60.f, nowMs()});
    }
  }

  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) { parts_.clear(); prevHp_.clear(); return; }
    uint64_t now = nowMs();
    float dt = lastFrame_ ? (float)(now - lastFrame_) / 1000.f : 0.016f;
    if (dt > 0.1f) dt = 0.1f;
    lastFrame_ = now;

    // burst on each fresh attack, centered on the crosshair
    uint64_t at = combat().attackAtMs;
    if (at != lastSeen_ && now - at < 100) {
      lastSeen_ = at;
      spawn(Vec2((float)s.windowW * 0.5f, (float)s.windowH * 0.5f), (int)m.fval("hit-effect-amount"), 1.f);
    }

    // totem pops: health snap to exactly 1 with a big drop before it
    if (m.bval("hit-effect-totem-pop")) {
      for (auto& e : s.entities) {
        if (e.kind != EntKind::Player || e.dead) continue;
        auto it = prevHp_.find(e.handle);
        if (it != prevHp_.end() && it->second > 3.5f && e.health >= 0.95f && e.health <= 1.05f) {
          Vec2 p;
          if (w2s(s, aimPoint(s, e, false), p))
            spawn(p, (int)(m.fval("hit-effect-amount") * 2.f), 1.3f);
        }
        prevHp_[e.handle] = e.health;
      }
      if (prevHp_.size() > 128) prevHp_.clear();
    }

    // physics + draw
    float lifeMs = m.fval("hit-effect-lifespan") * 1000.f;
    bool phys = m.bval("hit-effect-physics");
    std::vector<P> alive;
    alive.reserve(parts_.size());
    for (auto& p : parts_) {
      float age = (float)(now - p.born);
      if (age >= lifeMs) continue;
      if (phys) p.vy += 700.f * dt;
      p.x += p.vx * dt;
      p.y += p.vy * dt;
      float a = 1.f - age / lifeMs;
      uint32_t col = theme::accentMix(age / lifeMs);
      dl.circleFilled(Vec2(p.x, p.y), 2.2f, withAlpha(col, a), withAlpha(col, a * 0.5f), 6);
      alive.push_back(p);
    }
    parts_.swap(alive);
  }
};
REGISTER_BEHAVIOR(HitEffectB, "hit-effect");
} // namespace

// ==================================================================== Jump Circles
namespace {
struct JumpCirclesB : Behavior {
  struct Ring { Vec3 at; uint64_t born; };
  std::vector<Ring> rings_;
  std::unordered_map<uint64_t, bool> wasGround_;

  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) { rings_.clear(); wasGround_.clear(); return; }
    uint64_t now = nowMs();
    float duration = m.fval("jump-circles-duration");

    // spawn: ground -> air transitions
    bool selfOnly = m.bval("jump-circles-self-only");
    if (selfOnly) {
      static bool selfGround = true;
      if (selfGround && !s.self.onGround) rings_.push_back({s.self.pos, now});
      selfGround = s.self.onGround;
    } else {
      for (auto& e : s.entities) {
        if (e.kind != EntKind::Player || e.dead) continue;
        if (!isEnemyOf(s, e, true)) continue;
        bool& was = wasGround_[e.handle];
        if (was && !e.onGround) rings_.push_back({e.pos, now});
        was = e.onGround;
      }
      if (wasGround_.size() > 128) wasGround_.clear();
    }

    uint32_t col = m.bval("jump-circles-theme-color") ? theme::ACCENT : m.cval("jump-circles-color");
    float maxR = m.fval("jump-circles-max-radius");
    float thickB = m.fval("jump-circles-thickness");
    float glowB = m.fval("jump-circles-glow-distance");
    float focal = focalLen(s);
    std::vector<Ring> alive;
    alive.reserve(rings_.size());
    for (auto& r : rings_) {
      float age = (float)(now - r.born);
      float t = age / duration;
      if (t >= 1.f) continue;
      float d = s.self.eye.distTo(r.at);
      if (d > 64.f) continue;
      float px = focal / (d > 0.5f ? d : 0.5f);
      drawGroundCircle(dl, s, r.at, maxR * t, withAlpha(col, 0.9f * (1.f - t)), thickB * px);
      if (glowB > 0.f) // soft halo just outside the ring
        drawGroundCircle(dl, s, r.at, maxR * t + glowB, withAlpha(col, 0.25f * (1.f - t)), thickB * px * 2.f);
      alive.push_back(r);
    }
    rings_.swap(alive);
  }
};
REGISTER_BEHAVIOR(JumpCirclesB, "jump-circles");
} // namespace

// ==================================================================== No Bounce
namespace {
// the reference cancels the first-person hand bob while crystal modules swap; that's
// model-layer. The swap logic itself lives in the combat behaviors.
struct NoBounceB : Behavior {};
REGISTER_BEHAVIOR(NoBounceB, "no-bounce");
} // namespace

// ==================================================================== Ore Simulation
namespace {
struct OreSimulationB : Behavior {
  OreScanner scan_;
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) { scan_.hits.clear(); return; }
    if (!s.inGame || client().gameplayPaused()) return;
    bool gates[10] = {
      m.bval("ore-simulation-ores-coal"), m.bval("ore-simulation-ores-copper"), m.bval("ore-simulation-ores-iron"),
      m.bval("ore-simulation-ores-lapis"), m.bval("ore-simulation-ores-redstone"), m.bval("ore-simulation-ores-gold"),
      m.bval("ore-simulation-ores-diamond"), m.bval("ore-simulation-ores-emerald"), m.bval("ore-simulation-ores-quartz"),
      m.bval("ore-simulation-ores-ancient-debris")};
    scan_.scan(g, s.self.pos, gates);
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    scan_.draw(dl, s);
  }
  void onDisable(Module& m) override { scan_.hits.clear(); (void)m; }
};
REGISTER_BEHAVIOR(OreSimulationB, "ore-simulation");
} // namespace

// ==================================================================== Pearl Trajectory
namespace {
struct PearlTrajectoryB : Behavior {
  struct Path { std::vector<Vec3> pts; Vec3 land; bool landed = false; };
  std::unordered_map<uint64_t, Path> paths_;

  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) { paths_.clear(); return; }
    if (!s.inGame || client().gameplayPaused()) return;

    // live pearls and their per-tick velocity (pos - prevPos)
    std::vector<uint64_t> live;
    for (auto& e : s.entities) {
      if (e.dead || !contains(lower(e.typeName), "pearl")) continue;
      live.push_back(e.handle);
      Vec3 v = e.pos - e.prevPos;
      if (v.length() < 0.02f) continue; // resting / just spawned
      // vanilla thrown-projectile physics: 0.99 drag, 0.03 gravity per tick
      Path& p = paths_[e.handle];
      p.pts.clear();
      p.landed = false;
      Vec3 w = e.pos;
      for (int step = 0; step < 400; step++) {
        v = v * 0.99f;
        v.y -= 0.03f;
        w = w + v;
        if (g.blockAt(w)) { p.land = w; p.landed = true; break; }
        if (step % 6 == 0) p.pts.push_back(w);
      }
    }
    // prune pearls that landed / despawned
    for (auto it = paths_.begin(); it != paths_.end();) {
      bool keep = false;
      for (uint64_t h : live) if (h == it->first) { keep = true; break; }
      if (!keep) it = paths_.erase(it);
      else ++it;
    }
  }

  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    uint32_t col = m.bval("pearl-trajectory-theme-color") ? theme::ACCENT : m.cval("pearl-trajectory-line-color");
    bool line = m.bval("pearl-trajectory-render-line");
    for (auto& kv : paths_) {
      Path& p = kv.second;
      if (line) {
        Vec2 prev{};
        bool have = false;
        for (Vec3& w : p.pts) {
          Vec2 cur;
          if (w2s(s, w, cur)) {
            if (have) dl.line(prev, cur, withAlpha(col, 0.75f), 1.5f);
            prev = cur;
            have = true;
          } else have = false;
        }
      }
      if (!m.bval("pearl-trajectory-landing-tag") || !p.landed) continue;
      Vec2 lp;
      if (!w2s(s, p.land, lp)) continue;
      float d = s.self.eye.distTo(p.land);
      std::string tag = "Pearl " + std::to_string((int)(d + 0.5f)) + "m";
      float scale = m.fval("pearl-trajectory-tag-scale");
      float sz = 13.f * scale;
      Vec2 ts = dl.textSize(tag, sz);
      if (m.bval("pearl-trajectory-tag-background"))
        dl.rectFilled(Vec2(lp.x - ts.x * 0.5f - 5.f, lp.y - ts.y * 0.5f - 4.f),
                      Vec2(lp.x + ts.x * 0.5f + 5.f, lp.y + ts.y * 0.5f + 4.f), 0xB40F0F12u, 5.f);
      dl.text(Vec2(lp.x - ts.x * 0.5f, lp.y - ts.y * 0.5f), tag, 0xFFE8E6E3u, sz);
      dl.circleFilled(lp, 3.f * scale, withAlpha(theme::ACCENT, 0.8f), withAlpha(theme::ACCENT, 0.4f), 10);
    }
  }
  void onDisable(Module& m) override { paths_.clear(); (void)m; }
};
REGISTER_BEHAVIOR(PearlTrajectoryB, "pearl-trajectory");
} // namespace

// ==================================================================== Shield Renderer
namespace {
struct ShieldRendererB : Behavior {
  // the reference overlays the shield model; the snapshot exposes "is using an item"
  // as the raised-shield proxy, so the overlay is a box on the shielding body.
  // "Broken" (axe-disabled shields) isn't observable without per-item data.
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    if (!m.bval("shield-renderer-overlay")) return;
    std::string mode = m.enumVal("shield-renderer-render-mode");
    uint32_t col = mode == "Broken" ? m.cval("shield-renderer-broken-color") : m.cval("shield-renderer-default-color");
    Vec3 off(m.fval("shield-renderer-x-offset"), m.fval("shield-renderer-y-offset"), m.fval("shield-renderer-z-offset"));
    Vec3 scl(m.fval("shield-renderer-x-scale"), m.fval("shield-renderer-y-scale"), m.fval("shield-renderer-z-scale"));

    if (m.bval("shield-renderer-render-self") && s.self.usingItem) {
      Vec3 p = s.self.pos;
      Box3 b{Vec3(p.x - 0.3f, p.y, p.z - 0.3f), Vec3(p.x + 0.3f, p.y + 1.8f, p.z + 0.3f)};
      drawOne(dl, s, b, off, scl, col);
    }
    for (auto& e : s.entities) {
      if (e.kind != EntKind::Player || e.dead) continue;
      if (distTo(s, e) > 24.f) continue;
      // Normal/Broken only mark raised shields; Always marks everyone (held items
      // of other players aren't in the snapshot, so it can't filter holders).
      if (mode != "Always" && !e.usingItem) continue;
      drawOne(dl, s, entBox(e, 0.f), off, scl, col);
    }
  }
  void drawOne(DrawList& dl, const GameSnapshot& s, const Box3& b, const Vec3& off, const Vec3& scl, uint32_t col) {
    Vec3 c = (b.mn + b.mx) * 0.5f;
    Vec3 half = (b.mx - b.mn) * 0.5f;
    half = Vec3(half.x * scl.x, half.y * scl.y, half.z * scl.z);
    Box3 out{c - half + off, c + half + off};
    drawBox3D(dl, s, out, withAlpha(col, 0.9f), 1.5f);
    Vec2 tl, br;
    if (projBox(s, out, tl, br))
      dl.rectFilled(tl, br, withAlpha(col, 0.14f), 4.f); // glow fill behind the wireframe
  }
};
REGISTER_BEHAVIOR(ShieldRendererB, "shield-renderer");
} // namespace

// ==================================================================== Totem Animation
namespace {
struct TotemAnimationB : Behavior {
  // vanilla's pop animation length is a HUD-layer constant; the overlay marks the
  // pop itself with a burst whose speed/fade follow the Speed setting.
  struct P { float x, y, vx, vy; uint64_t born; };
  std::vector<P> parts_;
  std::unordered_map<uint64_t, float> prevHp_;
  uint64_t lastFrame_ = 0;

  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) { parts_.clear(); prevHp_.clear(); return; }
    uint64_t now = nowMs();
    float dt = lastFrame_ ? (float)(now - lastFrame_) / 1000.f : 0.016f;
    if (dt > 0.1f) dt = 0.1f;
    lastFrame_ = now;
    float speed = m.fval("totem-animation-speed");

    for (auto& e : s.entities) {
      if (e.kind != EntKind::Player || e.dead) continue;
      auto it = prevHp_.find(e.handle);
      if (it != prevHp_.end() && it->second > 3.5f && e.health >= 0.95f && e.health <= 1.05f) {
        Vec2 p;
        if (w2s(s, aimPoint(s, e, false), p)) {
          for (int i = 0; i < 24; i++) {
            float a = (float)(rng().next01() * 6.2831853);
            float sp = (140.f + (float)rng().next01() * 260.f) * speed;
            parts_.push_back({p.x, p.y, std::cos(a) * sp, std::sin(a) * sp - 40.f, now});
          }
        }
      }
      prevHp_[e.handle] = e.health;
    }
    if (prevHp_.size() > 128) prevHp_.clear();

    float lifeMs = 500.f / (speed > 0.1f ? speed : 0.1f);
    std::vector<P> alive;
    alive.reserve(parts_.size());
    for (auto& p : parts_) {
      float age = (float)(now - p.born);
      if (age >= lifeMs) continue;
      p.vy += 500.f * dt;
      p.x += p.vx * dt;
      p.y += p.vy * dt;
      float a = 1.f - age / lifeMs;
      uint32_t col = (p.vx + p.vy > 0.f) ? theme::GREEN : theme::YELLOW; // green/gold totem burst
      dl.circleFilled(Vec2(p.x, p.y), 2.5f, withAlpha(col, a), withAlpha(col, a * 0.5f), 6);
      alive.push_back(p);
    }
    parts_.swap(alive);
  }
};
REGISTER_BEHAVIOR(TotemAnimationB, "totem-animation");
} // namespace

// ==================================================================== Trails
namespace {
struct TrailsB : Behavior {
  struct Sample { Vec3 at; uint64_t t; };
  std::vector<Sample> samples_;
  uint64_t lastRec_ = 0;

  void frame(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load() || !s.inGame) { samples_.clear(); return; }
    if (nowMs() - lastRec_ < 100) return;
    lastRec_ = nowMs();
    if (m.bval("trails-self-only")) {
      samples_.push_back({s.self.pos, nowMs()});
    } else {
      samples_.push_back({s.self.pos, nowMs()});
      for (auto& e : s.entities)
        if (e.kind == EntKind::Player && !e.dead) samples_.push_back({e.pos, nowMs()});
    }
    uint64_t dur = (uint64_t)m.fval("trails-duration");
    std::vector<Sample> alive;
    for (auto& sm : samples_)
      if (nowMs() - sm.t < dur) alive.push_back(sm);
    samples_.swap(alive);
    if (samples_.size() > 400) samples_.erase(samples_.begin(), samples_.begin() + (samples_.size() - 400));
    (void)g;
  }

  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    uint32_t col = m.bval("trails-theme-color") ? theme::ACCENT : m.cval("trails-color");
    std::string mode = m.enumVal("trails-mode");
    float dur = m.fval("trails-duration");
    float size = m.fval("trails-size");
    float focal = focalLen(s);
    for (auto& sm : samples_) {
      float age = (float)(nowMs() - sm.t);
      float a = 1.f - age / dur;
      if (a <= 0.f) continue;
      float d = s.self.eye.distTo(sm.at);
      if (d > 64.f) continue;
      float px = focal / (d > 0.5f ? d : 0.5f);
      Vec2 p;
      if (!w2s(s, sm.at, p)) continue;
      if (mode == "Footsteps") {
        dl.circleFilled(p, 0.06f * px * size, withAlpha(col, a * 0.8f), withAlpha(col, a * 0.3f), 8);
      } else if (mode == "Ring") {
        drawGroundCircle(dl, s, sm.at, 0.4f * size, withAlpha(col, a * 0.7f), 0.03f * px);
      } else { // Particles: drifting dots
        float drift = (float)((int64_t)(sm.t % 2000) - 1000) * 0.02f;
        dl.circleFilled(Vec2(p.x + drift, p.y - drift * 0.5f), 0.05f * px * size,
                       withAlpha(col, a * 0.8f), withAlpha(col, a * 0.3f), 8);
      }
    }
  }
  void onDisable(Module& m) override { samples_.clear(); (void)m; }
};
REGISTER_BEHAVIOR(TrailsB, "trails");
} // namespace

// ==================================================================== Weather
namespace {
struct WeatherB : Behavior {
  struct Pt { float x, y, vx, vy, depth, phase; };
  std::vector<Pt> pts_;
  uint64_t lastFrame_ = 0;

  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) { pts_.clear(); return; }
    uint64_t now = nowMs();
    float dt = lastFrame_ ? (float)(now - lastFrame_) / 1000.f : 0.016f;
    if (dt > 0.1f) dt = 0.1f;
    lastFrame_ = now;

    float W = (float)s.windowW, H = (float)s.windowH;
    std::string mode = m.enumVal("weather-mode");
    int cap = (int)m.fval("weather-density");
    float speed = m.fval("weather-speed");
    float sizeMul = m.fval("weather-size");
    float radius = m.fval("weather-radius");
    float farFade = radius / 50.f;
    if (farFade < 0.3f) farFade = 0.3f;
    if (farFade > 1.f) farFade = 1.f;

    while ((int)pts_.size() < cap)
      pts_.push_back({(float)rng().next01() * W, (float)rng().next01() * H,
                      0.f, 0.f, (float)rng().next01(), (float)rng().next01() * 6.2831853f});

    uint32_t tint;
    if (m.bval("weather-theme-color")) {
      tint = mode == "Snow" ? theme::WHITE : (mode == "Embers" ? theme::ORANGE : (mode == "Fireflies" ? theme::YELLOW : theme::ACCENT));
    } else tint = m.cval("weather-color");

    for (auto& p : pts_) {
      if (mode == "Rain") {
        p.vy = 1000.f;
        p.vx = -60.f;
      } else if (mode == "Snow") {
        p.vy = 110.f;
        p.vx = 25.f * (float)std::sin(now / 900.0 + p.phase);
      } else if (mode == "Fireflies") {
        p.vy = 18.f * (float)std::sin(now / 1300.0 + p.phase);
        p.vx = 22.f * (float)std::cos(now / 1100.0 + p.phase * 2.f);
      } else { // Embers
        p.vy = -55.f;
        p.vx = 20.f * (float)std::sin(now / 700.0 + p.phase);
      }
      p.x += p.vx * speed * dt;
      p.y += p.vy * speed * dt;
      // wrap around the screen
      if (p.x < -20.f) p.x = W + 20.f;
      if (p.x > W + 20.f) p.x = -20.f;
      if (p.y < -30.f) p.y = H + 20.f;
      if (p.y > H + 30.f) p.y = -20.f;

      float size = sizeMul * (0.5f + p.depth);
      float a = farFade * (0.35f + 0.5f * p.depth);
      if (mode == "Fireflies") a *= 0.5f + 0.5f * (float)std::abs(std::sin(now / 400.0 + p.phase * 3.0)); // pulse
      if (mode == "Embers") a *= 0.5f + 0.5f * (float)std::abs(std::sin(now / 250.0 + p.phase * 5.0)); // flicker
      if (mode == "Rain") {
        dl.line(Vec2(p.x, p.y), Vec2(p.x - 2.f, p.y + 16.f), withAlpha(tint, a * 0.7f), 1.2f);
      } else {
        dl.circleFilled(Vec2(p.x, p.y), size, withAlpha(tint, a), withAlpha(tint, a * 0.4f), 6);
      }
    }
    if ((int)pts_.size() > cap) pts_.resize(cap);
  }
  void onDisable(Module& m) override { pts_.clear(); (void)m; }
};
REGISTER_BEHAVIOR(WeatherB, "weather");
} // namespace

// ==================================================================== XRay
namespace {
struct XrayB : Behavior {
  OreScanner scan_;
  bool gamma_ = false;
  void onDisable(Module& m) override {
    Game* g = client().game();
    if (gamma_ && g) g->setGamma(1.f);
    gamma_ = false;
    scan_.hits.clear();
    (void)m;
  }
  void tick(Module& m, Game& g, const GameSnapshot& s) override {
    if (!m.enabled.load()) return;
    if (!s.inGame || client().gameplayPaused()) return;
    if (m.bval("xray-full-bright") && !gamma_) { g.setGamma(15.f); gamma_ = true; }
    else if (!m.bval("xray-full-bright") && gamma_) { g.setGamma(1.f); gamma_ = false; }
    bool gates[10] = {true, true, true, true, true, true, true, true, true, true};
    scan_.scan(g, s.self.pos, gates);
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled.load() || !s.inGame) return;
    scan_.draw(dl, s);
  }
};
REGISTER_BEHAVIOR(XrayB, "xray");
} // namespace

} // namespace grinch::bh::pfx
