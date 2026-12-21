// Shared helpers for the ported the reference client behaviors: randomized ranges (their
// RangeSetting.randomInRange), per-module ms timers, inventory find/swap and the
// block-place face picking used by anchor/crystal/cart/cobweb placement modules.
#pragma once
#include "modules/helpers.h"
#include "modules/managers.h"
#include <algorithm>
#include <unordered_map>
#include <vector>
#include <string>

namespace grinch::bh::pfx {
using namespace grinch;

// ------------------------------------------------------------- randomized ranges
// A the reference "Range" setting generated as <base>-min / <base>-max; draw a fresh
// uniform sample like RangeSetting.randomInRange().
inline float rangeVal(Module& m, const char* base) {
  float a = m.fval((std::string(base) + "-min").c_str());
  float b = m.fval((std::string(base) + "-max").c_str());
  if (b < a) std::swap(a, b);
  return a + (b - a) * rng().next01();
}
inline uint64_t rangeMs(Module& m, const char* base) { return (uint64_t)(rangeVal(m, base) + 0.5f); }

// ------------------------------------------------------------- timer
struct Timer {
  uint64_t t0 = 0;
  void reset() { t0 = nowMs(); }
  bool elapsed(uint64_t ms) const { return t0 == 0 || nowMs() - t0 >= ms; }
};

// ------------------------------------------------------------- inventory
inline int hotbarFind(const PlayerInfo& p, const char* frag) { // hotbar slot 0..8
  std::string f = lower(frag);
  for (int i = 0; i < 9; i++)
    if (!p.hotbar[i].empty && contains(lower(p.hotbar[i].itemName), f)) return i;
  return -1;
}
inline int invFind(const PlayerInfo& p, const char* frag) { // player-menu slot 9..35
  std::string f = lower(frag);
  for (int i = 0; i < 27; i++)
    if (!p.mainInv[i].empty && contains(lower(p.mainInv[i].itemName), f)) return 9 + i;
  return -1;
}
inline bool holdingLike(const PlayerInfo& p, const char* frag) {
  return contains(lower(p.heldName), lower(frag));
}
// Swap a player-menu inventory slot with hotbar slot `hotbarIdx` (SlotActionType.SWAP).
inline void swapToHotbar(Game& g, int menuSlot, int hotbarIdx) { g.clickSlot(menuSlot, hotbarIdx, "SWAP"); }

// ------------------------------------------------------------- placement
// dir conventions follow utility.cpp Block-in: 0 DOWN, 1 UP, 2 NORTH, 3 SOUTH, 4 WEST, 5 EAST
inline bool solidAt(Game& g, const Vec3& block) {
  return g.blockAt(Vec3(block.x + 0.5f, block.y + 0.5f, block.z + 0.5f));
}
struct PlaceTarget { Vec3 hit, block; int dir; };
inline bool placeViaAny(Game& g, const Vec3& cell, PlaceTarget& out);
inline bool rayBlocked(Game& g, const Vec3& a, const Vec3& b);

// does the eye->p segment pass through a hittable entity's box? (reference
// RaycastUtil: ProjectileUtil.raycast over spectator-free, canHit entities)
inline bool entityInTheWay(const GameSnapshot& s, const Vec3& eye, const Vec3& p) {
  Vec3 d = p - eye;
  for (auto& e : s.entities) {
    if (e.dead || e.kind == EntKind::Item || e.kind == EntKind::Other) continue;
    float hw = e.size.x * 0.5f;
    float mn[3] = { e.pos.x - hw, e.pos.y, e.pos.z - hw }, mx[3] = { e.pos.x + hw, e.pos.y + e.size.y, e.pos.z + hw };
    float o[3] = { eye.x, eye.y, eye.z }, v[3] = { d.x, d.y, d.z };
    float t0 = 0.f, t1 = 1.f;
    bool hit = true;
    for (int k = 0; k < 3 && hit; k++) { // slab test
      if (std::abs(v[k]) < 1e-6f) { if (o[k] < mn[k] || o[k] > mx[k]) hit = false; continue; }
      float a = (mn[k] - o[k]) / v[k], b = (mx[k] - o[k]) / v[k];
      if (a > b) std::swap(a, b);
      t0 = std::max(t0, a); t1 = std::min(t1, b);
      if (t0 > t1) hit = false;
    }
    if (hit) return true;
  }
  return false;
}

// Reference RaycastUtil: a point on `support`'s `dir` face we can legitimately
// click -- within 4.25 of the eye, the face turned toward us, and nothing (block
// or entity) between. Face centre first, then its corners; nearest wins.
inline bool visibleFacePoint(Game& g, const GameSnapshot& s, const Vec3& support, int dir, Vec3& out) {
  static const float nrm[6][3] = { {0,-1,0}, {0,1,0}, {0,0,-1}, {0,0,1}, {-1,0,0}, {1,0,0} };
  const float* n = nrm[dir];
  Vec3 c(support.x + .5f + n[0] * .5f, support.y + .5f + n[1] * .5f, support.z + .5f + n[2] * .5f);
  Vec3 eye = s.self.eye;
  if ((eye.x - c.x) * n[0] + (eye.y - c.y) * n[1] + (eye.z - c.z) * n[2] <= 0.f) return false; // back face
  // face centre, then inset corners (the reference's 0.1 / 0.9 grid)
  Vec3 pts[5] = { c, c, c, c, c };
  int ax[2], k = 0;
  for (int i = 0; i < 3; i++) if (n[i] == 0.f) ax[k++] = i;
  const float off[4][2] = { {-.4f, -.4f}, {.4f, -.4f}, {-.4f, .4f}, {.4f, .4f} };
  for (int i = 0; i < 4; i++) {
    float* comp[3] = { &pts[i + 1].x, &pts[i + 1].y, &pts[i + 1].z };
    *comp[ax[0]] += off[i][0];
    *comp[ax[1]] += off[i][1];
  }
  bool found = false;
  float best = 1e9f;
  for (int i = 0; i < 5; i++) {
    float d = eye.distTo(pts[i]);
    if (d > 4.25f) continue;
    // nudge the end point onto our side of the face so the walk stops before the support block
    Vec3 end(pts[i].x + n[0] * 0.01f, pts[i].y + n[1] * 0.01f, pts[i].z + n[2] * 0.01f);
    if (rayBlocked(g, eye, end) || entityInTheWay(s, eye, end)) continue;
    if (i == 0) { out = pts[0]; return true; } // centre preferred
    if (d < best) { best = d; out = pts[i]; found = true; }
  }
  return found;
}

// Pick the support face to click for placing into `cell`. Reference order: a
// visible, in-reach face (top first); when none qualifies fall back to the
// first solid neighbour as before, so nothing that placed before stops placing.
inline bool placeVia(Game& g, const Vec3& cell, PlaceTarget& out) {
  const GameSnapshot& s = client().snap();
  // (support offset, clicked face dir) -- floor first, then sides, then ceiling
  static const int cand[6][4] = { {0,-1,0, 1}, {-1,0,0, 5}, {1,0,0, 4}, {0,0,-1, 3}, {0,0,1, 2}, {0,1,0, 0} };
  for (auto& c : cand) {
    Vec3 sup(cell.x + c[0], cell.y + c[1], cell.z + c[2]);
    if (!solidAt(g, sup)) continue;
    Vec3 hit;
    if (visibleFacePoint(g, s, sup, c[3], hit)) { out = {hit, sup, c[3]}; return true; }
  }
  return placeViaAny(g, cell, out);
}
inline bool placeViaAny(Game& g, const Vec3& cell, PlaceTarget& out) {
  if (solidAt(g, Vec3(cell.x, cell.y - 1, cell.z))) { // floor below -> its top face
    out = {Vec3(cell.x + .5f, cell.y, cell.z + .5f), Vec3(cell.x, cell.y - 1, cell.z), 1};
    return true;
  }
  static const int dx[4] = {-1, 1, 0, 0}, dz[4] = {0, 0, -1, 1};
  static const int face[4] = {5, 4, 3, 2};
  for (int i = 0; i < 4; i++) {
    Vec3 n(cell.x + dx[i], cell.y, cell.z + dz[i]);
    if (solidAt(g, n)) {
      out = {Vec3(cell.x + .5f, cell.y + .5f, cell.z + .5f) - Vec3(dx[i] * .5f, 0.f, dz[i] * .5f), n, face[i]};
      return true;
    }
  }
  if (solidAt(g, Vec3(cell.x, cell.y + 1, cell.z))) { // ceiling -> its bottom face
    out = {Vec3(cell.x + .5f, cell.y + 1.f, cell.z + .5f), Vec3(cell.x, cell.y + 1, cell.z), 0};
    return true;
  }
  return false;
}
// Right-click the best face of an (empty) cell to place a block/crystal/anchor into it.
inline bool placeAt(Game& g, const Vec3& cell) {
  PlaceTarget t;
  if (!placeVia(g, cell, t)) return false;
  g.useItemOn(t.hit, t.block, t.dir);
  return true;
}
inline Vec3 blockCoord(const Vec3& p) { return Vec3(std::floor(p.x), std::floor(p.y), std::floor(p.z)); }

// ------------------------------------------------------------- silent aim
// Silent Aim FOV (reference WorldUtil.e): a silent rotation may only turn this
// far off the camera yaw. GRINCH's silent aim acts instantly per action, so a
// target outside the cap means "not this tick" (the reference clamps and waits).
inline bool silentFovOk(const GameSnapshot& s, float yaw, float fovDeg) {
  return std::abs(wrapDegrees(yaw - s.self.yaw)) <= fovDeg;
}
// Aim an action. silent: full yaw + pitch, put back by silentRestore() in the
// same frame (the camera never moves); not silent: a real, kept camera turn.
inline void aimAction(float yaw, float pitch) { rot::snap(yaw, pitch); }
inline void silentRestore(const GameSnapshot& s) { rot::snap(s.self.yaw, s.self.pitch); }

// ------------------------------------------------------------- looking / throwing
inline void lookAt(Game& g, const GameSnapshot& s, const Vec3& p) {
  float yaw, pitch;
  anglesTo(s.self.eye, p, yaw, pitch);
  (void)g;
  rot::write(yaw, pitch, rot::Prio::Combat); // applied by the rotation manager at frame end
}
// Use the held item toward a yaw/pitch (the reference-style "throw" of pearls/charges).
inline void throwToward(Game& g, float yaw, float pitch) {
  rot::snap(yaw, pitch); // the direction must land before the use
  g.useItem();
}

// ------------------------------------------------------------- entity queries
// The reference TargetManager consensus for the ported modules: the shared
// combat target (what aim assist / kill aura / strafe are fighting) when it is
// an enemy player in range, else this module's own nearest pick.
inline const EntityInfo* playerTarget(const GameSnapshot& s, float range) {
  const EntityInfo* p = tgt::primary(s);
  if (p && p->kind == EntKind::Player && distTo(s, *p) <= range) return p;
  return bestTarget(s, "Players", range, 180.f, false);
}
inline const EntityInfo* nearestOf(const GameSnapshot& s, EntKind kind, float range) {
  const EntityInfo* best = nullptr;
  float bd = 1e9f;
  for (auto& e : s.entities) {
    if (e.kind != kind || e.dead) continue;
    if (kind == EntKind::Player && !isEnemyOf(s, e, false)) continue;
    float d = distTo(s, e);
    if (d < range && d < bd) { bd = d; best = &e; }
  }
  return best;
}
inline std::vector<const EntityInfo*> allOf(const GameSnapshot& s, EntKind kind, float range) {
  std::vector<const EntityInfo*> out;
  for (auto& e : s.entities) {
    if (e.kind != kind || e.dead) continue;
    if (kind == EntKind::Player && !isEnemyOf(s, e, false)) continue;
    if (distTo(s, e) <= range) out.push_back(&e);
  }
  return out;
}
inline const EntityInfo* findNamed(const GameSnapshot& s, const char* frag, float range) {
  std::string f = lower(frag);
  const EntityInfo* best = nullptr;
  float bd = 1e9f;
  for (auto& e : s.entities) {
    // a dropped "Minecart with TNT" ITEM matches by name -- attacking an item gets
    // you kicked ("Attempting to attack an invalid entity")
    if (e.dead || e.kind == EntKind::Item || e.kind == EntKind::Projectile) continue;
    if (!contains(lower(e.typeName), f) && !contains(lower(e.name), f)) continue;
    float d = distTo(s, e);
    if (d < range && d < bd) { bd = d; best = &e; }
  }
  return best;
}

// ------------------------------------------------------------- explosion damage
// Reference DamageUtil = the vanilla pipeline. Blast radius is 2 x power;
// exposure = share of rays from a grid on the target's hitbox that reach the
// blast unobstructed; impact = (1 - dist / radius) * exposure;
// raw = (impact^2 + impact) / 2 * 7 * radius + 1; then difficulty, armor +
// toughness, Resistance, and protection EPF (Protection + 2 x Blast Protection).
constexpr float kPowerCrystal = 6.f;
constexpr float kPowerAnchor = 5.f;
// TNT minecart: 4 + random * 1.5 * min(horizontal speed, 5); the reference
// assumes the worst case (random = 1).
inline float tntCartPower(const EntityInfo& cart) {
  Vec3 v = cart.pos - cart.prevPos;
  return 4.f + 1.5f * std::min(std::sqrt(v.x * v.x + v.z * v.z), 5.f);
}

struct BlastTarget {
  Vec3 pos;                 // feet
  Vec2 size{0.6f, 1.8f};    // width, height (the exposure grid spans this box)
  float armor = 0, toughness = 0;
  int resistance = 0, epf = 0;
  bool immune = false;      // creative
};
inline BlastTarget blastTarget(const EntityInfo& e, const Vec3* at = nullptr) {
  BlastTarget t;
  t.pos = at ? *at : e.pos; t.size = e.size;
  t.armor = e.armor; t.toughness = e.toughness; t.resistance = e.resistance; t.epf = e.blastEpf;
  t.immune = e.kind == EntKind::Player && e.tabGameMode == 1;
  return t;
}
inline BlastTarget blastSelf(const GameSnapshot& s, const Vec3* at = nullptr) {
  BlastTarget t;
  t.pos = at ? *at : s.self.pos;
  t.size = Vec2(0.6f, s.self.sneaking ? 1.5f : 1.8f);
  t.armor = s.self.armor; t.toughness = s.self.toughness; t.resistance = s.self.resistance;
  t.epf = s.self.blastEpf; t.immune = s.self.gameMode == 1;
  return t;
}
// an unarmored player-sized body standing at `feet` (predicted landings)
inline BlastTarget blastPoint(const Vec3& feet) { BlastTarget t; t.pos = feet; return t; }

// solid-block lookup memoized for the frame: one evaluation casts ~45 rays, and
// modules score many candidate spots per tick
struct SolidCache { std::unordered_map<uint64_t, bool> map; uint64_t frame = ~0ull; };
inline SolidCache& solidCache() { static SolidCache c; return c; }
inline void solidCacheReset() { solidCache().map.clear(); } // world changed mid-frame (tests)
inline bool solidCached(Game& g, int x, int y, int z) {
  auto& cache = solidCache().map;
  uint64_t& frame = solidCache().frame;
  uint64_t now = client().snap().time;
  if (now != frame) { cache.clear(); frame = now; }
  uint64_t k = ((uint64_t)(uint32_t)(x & 0x3FFFFFF) << 38) | ((uint64_t)(uint32_t)(y & 0xFFF) << 26) |
               (uint64_t)(uint32_t)(z & 0x3FFFFFF);
  auto it = cache.find(k);
  if (it != cache.end()) return it->second;
  bool v = g.blockAt(Vec3(x + .5f, y + .5f, z + .5f));
  cache.emplace(k, v);
  return v;
}

// Does a solid block sit between a and b? Voxel walk (Amanatides-Woo). The
// blast's own block is skipped: an exploding anchor is gone before it blasts.
inline bool rayBlocked(Game& g, const Vec3& a, const Vec3& b) {
  int x = (int)std::floor(a.x), y = (int)std::floor(a.y), z = (int)std::floor(a.z);
  int ex = (int)std::floor(b.x), ey = (int)std::floor(b.y), ez = (int)std::floor(b.z);
  Vec3 d = b - a;
  int sx = d.x > 0 ? 1 : (d.x < 0 ? -1 : 0), sy = d.y > 0 ? 1 : (d.y < 0 ? -1 : 0), sz = d.z > 0 ? 1 : (d.z < 0 ? -1 : 0);
  auto first = [](float p, float dd, int cell, int st) {
    if (st == 0) return 1e30f;
    float edge = st > 0 ? (float)(cell + 1) : (float)cell;
    return (edge - p) / dd;
  };
  float tx = first(a.x, d.x, x, sx), ty = first(a.y, d.y, y, sy), tz = first(a.z, d.z, z, sz);
  float dx = sx ? std::abs(1.f / d.x) : 1e30f, dy = sy ? std::abs(1.f / d.y) : 1e30f, dz = sz ? std::abs(1.f / d.z) : 1e30f;
  for (int guard = 0; guard < 64; guard++) {
    if (x == ex && y == ey && z == ez) return false; // reached the blast's own block
    if (solidCached(g, x, y, z)) return true;
    if (tx < ty && tx < tz) { x += sx; tx += dx; }
    else if (ty < tz) { y += sy; ty += dy; }
    else { z += sz; tz += dz; }
  }
  return false;
}

// vanilla Explosion.getSeenPercent over the target's bounding box
inline float blastExposure(Game& g, const Vec3& blast, const BlastTarget& t) {
  double minX = t.pos.x - t.size.x * 0.5, maxX = t.pos.x + t.size.x * 0.5;
  double minY = t.pos.y, maxY = t.pos.y + t.size.y;
  double minZ = t.pos.z - t.size.x * 0.5, maxZ = t.pos.z + t.size.x * 0.5;
  double sx = 1.0 / ((maxX - minX) * 2.0 + 1.0), sy = 1.0 / ((maxY - minY) * 2.0 + 1.0), sz = 1.0 / ((maxZ - minZ) * 2.0 + 1.0);
  double ox = (1.0 - std::floor(1.0 / sx) * sx) / 2.0, oz = (1.0 - std::floor(1.0 / sz) * sz) / 2.0;
  int seen = 0, total = 0;
  for (double fx = 0.0; fx <= 1.0; fx += sx)
    for (double fy = 0.0; fy <= 1.0; fy += sy)
      for (double fz = 0.0; fz <= 1.0; fz += sz) {
        Vec3 p((float)(minX + (maxX - minX) * fx + ox), (float)(minY + (maxY - minY) * fy),
               (float)(minZ + (maxZ - minZ) * fz + oz));
        if (!rayBlocked(g, p, blast)) seen++;
        total++;
      }
  return total ? (float)seen / (float)total : 0.f;
}

inline float blastDamage(Game& g, const GameSnapshot& s, const Vec3& blast, float power, const BlastTarget& t) {
  if (t.immune) return 0.f;
  float radius = power * 2.f;
  float dist = t.pos.distTo(blast);
  if (dist > radius) return 0.f;
  float impact = (1.f - dist / radius) * blastExposure(g, blast, t);
  float dmg = (impact * impact + impact) / 2.f * 7.f * radius + 1.f;
  switch (s.difficulty) { // reference: peaceful 0, easy min(d/2+1, d), hard 1.5x
    case 0: return 0.f;
    case 1: dmg = std::min(dmg / 2.f + 1.f, dmg); break;
    case 3: dmg = dmg * 1.5f; break;
    default: break;
  }
  // armor + toughness (vanilla CombatRules.getDamageAfterAbsorb)
  float f = 2.f + t.toughness / 4.f;
  float a = std::max(t.armor * 0.2f, std::min(t.armor - dmg / f, 20.f));
  dmg *= 1.f - a / 25.f;
  dmg *= std::max(0.f, 1.f - 0.2f * (float)t.resistance);                  // Resistance
  dmg *= 1.f - std::max(0.f, std::min((float)t.epf, 20.f)) / 25.f;          // protection EPF
  return std::max(0.f, dmg);
}

// Simulate a projectile forward under gravity; returns the landing position.
// v0 = per-tick velocity (blocks/tick), gravity per tick, maxTicks flight cap.
// First solid block entered on the a->b segment (voxel walk); `hit` = entry point.
inline bool firstSolidOnSegment(Game& g, const Vec3& a, const Vec3& b, Vec3& hit) {
  int x = (int)std::floor(a.x), y = (int)std::floor(a.y), z = (int)std::floor(a.z);
  int ex = (int)std::floor(b.x), ey = (int)std::floor(b.y), ez = (int)std::floor(b.z);
  Vec3 d = b - a;
  int sx = d.x > 0 ? 1 : (d.x < 0 ? -1 : 0), sy = d.y > 0 ? 1 : (d.y < 0 ? -1 : 0), sz = d.z > 0 ? 1 : (d.z < 0 ? -1 : 0);
  auto first = [](float p, float dd, int cell, int st) {
    if (st == 0) return 1e30f;
    return ((st > 0 ? (float)(cell + 1) : (float)cell) - p) / dd;
  };
  float tx = first(a.x, d.x, x, sx), ty = first(a.y, d.y, y, sy), tz = first(a.z, d.z, z, sz);
  float dx = sx ? std::abs(1.f / d.x) : 1e30f, dy = sy ? std::abs(1.f / d.y) : 1e30f, dz = sz ? std::abs(1.f / d.z) : 1e30f;
  float t = 0.f;
  for (int guard = 0; guard < 64; guard++) {
    if (solidCached(g, x, y, z)) { hit = a + d * std::min(1.f, t); return true; }
    if (x == ex && y == ey && z == ez) return false;
    if (tx < ty && tx < tz) { t = tx; x += sx; tx += dx; }
    else if (ty < tz) { t = ty; y += sy; ty += dy; }
    else { t = tz; z += sz; tz += dz; }
  }
  return false;
}

// Projectile / falling-body landing prediction (reference TrajectoriesHelper
// = the vanilla tick). Thrown items (pearls, wind charges): gravity, drag 0.99,
// then move. A falling living body (living = true): move, then gravity, then
// drag (0.98 vertical, 0.91 horizontal). Each step is swept as a segment, so
// fast projectiles no longer tunnel through thin floors.
inline Vec3 simulateLanding(const Vec3& pos, const Vec3& v0, float gravity, float restitution,
                           int maxTicks, bool* hitGroundOut = nullptr, bool living = false) {
  Vec3 p = pos, v = v0;
  Game* g = client().game();
  for (int i = 0; i < maxTicks; i++) {
    if (!living) { v.y -= gravity; v = v * 0.99f; }
    Vec3 next = p + v;
    Vec3 hit;
    if (g && firstSolidOnSegment(*g, p, next, hit)) {
      if (hitGroundOut) *hitGroundOut = true;
      return hit;
    }
    p = next;
    if (living) { v.y = (v.y - gravity) * 0.98f; v.x *= 0.91f; v.z *= 0.91f; }
    if (restitution > 0.f && p.y < -64.f) break;
    if (p.y < -128.f) break; // fell out of the world
  }
  if (hitGroundOut) *hitGroundOut = false;
  return p;
}

// Per-entity velocity estimate from successive snapshots (blocks per tick).
struct VelTracker {
  std::unordered_map<uint64_t, std::pair<Vec3, uint64_t>> last;
  Vec3 velocity(uint64_t handle, const Vec3& pos) {
    uint64_t now = nowMs();
    Vec3 v;
    auto it = last.find(handle);
    if (it != last.end() && now > it->second.second) {
      float dt = (float)(now - it->second.second) / 50.f; // ticks
      if (dt > 0.f) {
        v = (pos - it->second.first) / dt;
        v.y = 0.f; // the tracked pos is feet; vertical noise is huge
      }
    }
    last[handle] = {pos, now};
    return v;
  }
};

} // namespace grinch::bh::pfx
