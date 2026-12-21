// Shared behavior toolkit implementation (see modules/helpers.h).
#include "modules/helpers.h"
#include "modules/managers.h"
#include <unordered_map>
#include <deque>
#include <cmath>

namespace grinch::bh {

// ---------------------------------------------------------------- combat shared
static CombatShared g_combat;
CombatShared& combat() { return g_combat; }
void registerAttack(uint64_t handle) {
  CombatShared& c = g_combat;
  uint64_t now = nowMs();
  if (handle && handle == c.attackHandle && now - c.attackAtMs < 2000) c.comboHits++;
  else c.comboHits = handle ? 1 : 0;
  c.attackAtMs = now;
  c.attackHandle = handle;
  atk::noteAttack(); // the swing gate learns which module swung
}
void registerFollowUp() {
  g_combat.followUpAtMs = nowMs();
  atk::noteAttack();
}

// ---------------------------------------------------------------- anti-bot marks
static std::unordered_map<uint64_t, bool> g_botMarks;
bool isBotMarked(uint64_t handle) {
  auto it = g_botMarks.find(handle);
  return it != g_botMarks.end() && it->second;
}
void setBotMark(uint64_t handle, bool bot) { g_botMarks[handle] = bot; }

// ---------------------------------------------------------------- backtrack history
struct TrackEntry { Vec3 pos; uint64_t t; };
static std::unordered_map<uint64_t, std::deque<TrackEntry>> g_history;

void trackPosition(uint64_t handle, const Vec3& pos) {
  auto& h = g_history[handle];
  uint64_t now = nowMs();
  h.push_back({pos, now});
  while (!h.empty() && now - h.front().t > 1200) h.pop_front(); // 1.2s history
  if (g_history.size() > 512) g_history.erase(g_history.begin());
}

Vec3 backtrackedPos(uint64_t handle, float delayMs, const Vec3& fallback) {
  auto it = g_history.find(handle);
  if (it == g_history.end() || it->second.empty()) return fallback;
  uint64_t cutoff = nowMs() - (uint64_t)delayMs;
  const Vec3* best = &it->second.front().pos;
  for (auto& e : it->second) {
    if (e.t <= cutoff) best = &e.pos;   // newest sample that is at least delayMs old
    else break;
  }
  return *best;
}

// Backtrack render state composes the backtrack module + reach's backtrack ticks,
// recomputed once per frame (cached on client().frameCount).
static uint64_t s_btFrame = (uint64_t)-1;
static bool s_btActive = false;
static float s_btDelay = 0.f;
static void recomputeBacktrack() {
  s_btActive = false;
  s_btDelay = 0.f;
  Module* bt = client().mm().byId("backtrack");
  if (bt && bt->enabled.load()) {
    s_btActive = true;
    s_btDelay = std::max(s_btDelay, bt->fval("backtrack-delay"));
  }
  Module* r = client().mm().byId("reach");
  if (r && r->enabled.load() && r->fval("reach-backtrack-ticks") > 0.f) {
    s_btActive = true;
    s_btDelay = std::max(s_btDelay, r->fval("reach-backtrack-ticks") * 50.f);
  }
}
bool backtrackActive() {
  if (s_btFrame != client().frameCount) { s_btFrame = client().frameCount; recomputeBacktrack(); }
  return s_btActive;
}
float backtrackDelay() {
  backtrackActive(); // refresh cache
  return s_btDelay;
}

// ---------------------------------------------------------------- fake-lag state
static bool g_fakeLagging = false;
bool fakeLagging() { return g_fakeLagging; }
void setFakeLagging(bool on) { g_fakeLagging = on; }

// ---------------------------------------------------------------- reach live values
static float g_reachCurrent = -1.f;
float reachHitboxExpand() {
  Module* m = client().mm().byId("reach");
  if (!m || !m->enabled.load()) return 0.f;
  return m->fval("reach-hitboxes");
}
float reachLimit() {
  Module* m = client().mm().byId("reach");
  if (!m || !m->enabled.load()) return 3.f;
  if (g_reachCurrent > 0.f) return g_reachCurrent; // the reference: live per-attack roll
  float r = m->fval("reach-max-range");
  if (m->bval("reach-combo-mode")) {
    float maxHits = m->fval("reach-max-hits");
    if (maxHits > 0.5f && (float)g_combat.comboHits >= maxHits) r = m->fval("reach-min-range");
  }
  return r;
}
void setReachCurrent(float blocks) { g_reachCurrent = blocks; }
float reachCurrent() { return g_reachCurrent; }

// ---------------------------------------------------------------- misplace
Vec3 misplaceOffset(const GameSnapshot& s, const EntityInfo& e) {
  Module* m = client().mm().byId("misplace");
  if (!m || !m->enabled.load()) return Vec3();
  float d = s.self.pos.distTo(e.pos);
  if (d >= m->fval("misplace-min-range") + 3.f) return Vec3();
  // push 1.2 blocks further away from us (or towards us in disadvantage mode)
  Vec3 dir = (e.pos - s.self.pos);
  dir.y = 0;
  if (dir.length() < 0.01f) return Vec3();
  dir = dir.normalized();
  float amt = m->bval("misplace-disadvantage-mode") ? -1.2f : 1.2f;
  // In disadvantage mode players get pulled closer so they look like cheaters when they hit us.
  return dir * amt;
}

Vec3 effPos(const GameSnapshot& s, const EntityInfo& e) {
  Vec3 p = e.pos;
  if (backtrackActive()) p = backtrackedPos(e.handle, backtrackDelay(), p);
  return p + misplaceOffset(s, e);
}

// ---------------------------------------------------------------- hit-select
// height of an entity's feet above the first solid block under it (reference
// PositionUtil.a_double: a downward ray; 256 when nothing is below)
static float heightAboveGround(const EntityInfo& e) {
  Game* g = client().game();
  if (!g) return 0.f;
  int by = (int)std::floor(e.pos.y - 0.001f);
  for (int i = 0; i < 6; i++, by--)
    if (g->blockAt(Vec3(e.pos.x, (float)by + 0.5f, e.pos.z))) return e.pos.y - (float)(by + 1);
  return 256.f;
}

// Hit Select (reference HitFix): hold the hit while the target can't take it
// properly -- still in its hurt window (Damage Tick) or airborne more than 0.3
// blocks (Only On Ground). Weapon Only limits the rules to holding a sword.
bool hitSelectAllows(const GameSnapshot& s, uint64_t handle, bool* fakeSwing) {
  Module* m = client().mm().byId("hit-select");
  if (fakeSwing) *fakeSwing = false;
  if (!m || !m->enabled.load()) return true;
  const EntityInfo* e = byHandle(s, handle);
  if (!e || e->kind != EntKind::Player) return true; // the reference only fixes hits on players
  if (m->bval("hit-select-weapon-only") && !contains(s.self.heldName, "sword")) return true;
  bool hold = (m->bval("hit-select-damage-tick") && e->hurtTime > 0) ||
              (m->bval("hit-select-only-on-ground") && !e->onGround && heightAboveGround(*e) > 0.3f);
  if (hold) {
    // this runs every frame and each swing goes to the server: one per Fake swing ms
    static uint64_t lastFakeMs = 0;
    float gap = m->fval("hit-select-fake-swing");
    if (fakeSwing && gap > 0.f && nowMs() - lastFakeMs >= (uint64_t)gap) { *fakeSwing = true; lastFakeMs = nowMs(); }
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- predicates
bool holdingWeaponX(const GameSnapshot& s) {
  if (s.self.holdingWeapon) return true; // fillPlayer already counts axes per options-axes-are-weapons
  Module* m = client().mm().byId("options");
  return m && m->enabled.load() && m->bval("options-axes-are-weapons") && contains(s.self.heldName, "axe");
}
bool holdingTool(const GameSnapshot& s) {
  const std::string& n = s.self.heldName;
  return contains(n, "pickaxe") || contains(n, "axe") || contains(n, "shovel") || contains(n, "hoe");
}
bool holdingBow(const GameSnapshot& s) { return contains(s.self.heldName, "bow"); }

bool isEnemyOf(const GameSnapshot& s, const EntityInfo& e, bool forVisuals) {
  if (e.dead || e.kind != EntKind::Player) return false;
  // friends
  Module* fm = client().mm().byId("friends");
  if (e.friend_ && fm && fm->enabled.load() &&
      (forVisuals ? fm->bval("friends-ignore-friends-for-visuals") : true)) return false;
  // teams
  Module* tm = client().mm().byId("teams");
  if (tm && tm->enabled.load()) {
    std::string mode = tm->enumVal("teams-team-mode");
    if (mode != "Disabled" &&
        (forVisuals ? tm->bval("teams-ignore-teams-for-visuals") : true)) {
      // Server: same scoreboard team object. Color: same scoreboard team color.
      bool same = e.teammate ||
                  (mode == "Color" && e.teamColor != 0xFFFFFFFFu &&
                   e.teamColor == s.self.teamColor);
      if (same) return false;
    }
  }
  // anti-bot
  Module* ab = client().mm().byId("anti-bot");
  if (ab && ab->enabled.load() && isBotMarked(e.handle)) {
    if (forVisuals ? ab->bval("anti-bot-ignore-for-visuals") : true) return false;
  }
  return true;
}

uint32_t entityColor(const GameSnapshot& s, const EntityInfo& e, uint32_t enemyColorOverride) {
  if (e.friend_) {
    Module* fm = client().mm().byId("friends");
    if (fm && fm->bval("friends-friend-color")) return theme::GREEN;
  }
  if (e.teammate) {
    Module* tm = client().mm().byId("teams");
    if (tm && tm->bval("teams-team-color")) return theme::YELLOW;
  }
  if (e.teamColor != 0xFFFFFFFFu) return e.teamColor;
  if (enemyColorOverride) return enemyColorOverride;
  return theme::ACCENT;
}

// ---------------------------------------------------------------- targeting
const EntityInfo* byHandle(const GameSnapshot& s, uint64_t handle) {
  for (auto& e : s.entities) if (e.handle == handle) return &e;
  return nullptr;
}

const EntityInfo* bestTarget(const GameSnapshot& s, const std::string& type, float range,
                             float fovDeg, bool invisibles, uint64_t preferHandle,
                             const std::string& sort) {
  CameraInfo cam = s.camera();
  const EntityInfo* best = nullptr;
  float bestScore = 1e9f;
  for (auto& e : s.entities) {
    if (!targetMatch(e, type)) continue;
    // isEnemyOf only admits players (friends/teams); without this split the
    // "Entities"/"All" target types could never pick a mob or crystal
    if (e.kind == EntKind::Player ? !isEnemyOf(s, e, false) : e.dead) continue;
    if (e.invisible && !invisibles) continue;
    float d = distTo(s, e);
    if (d > range) continue;
    if (preferHandle && e.handle == preferHandle) { best = &e; break; } // locked target wins
    float ang = cam.angleTo(effPos(s, e));
    if (ang > fovDeg) continue;
    float score;
    if (sort == "Closest") score = d;
    else if (sort == "Crosshair") score = ang;
    else if (sort == "Lowest HP") score = e.health + e.absorption + d * 0.01f;
    else if (sort == "Lowest Armor") score = e.armor + d * 0.01f;
    else score = ang + d * 0.5f; // prefer crosshair, then close
    if (score < bestScore) { bestScore = score; best = &e; }
  }
  return best;
}

Vec3 aimPoint(const GameSnapshot& s, const EntityInfo& e, bool adaptive) {
  Vec3 p = effPos(s, e);
  float expand = reachHitboxExpand();
  if (!adaptive) return Vec3(p.x, p.y + e.size.y * 0.75f, p.z);
  // adaptive: closest point of the (expanded) box to our eye, biased to chest height
  Box3 b = entBox(e, expand);
  Vec3 eye = s.self.eye;
  Vec3 c;
  c.x = std::max(b.mn.x, std::min(eye.x, b.mx.x));
  c.y = std::max(b.mn.y + e.size.y * 0.4f, std::min(eye.y, b.mx.y));
  c.z = std::max(b.mn.z, std::min(eye.z, b.mx.z));
  return c;
}

// ---------------------------------------------------------------- geometry / draw
Box3 entBox(const EntityInfo& e, float expand) {
  Vec3 p = e.pos; // raw box (expansion covers backtrack/misplace visually)
  float hw = e.size.x * 0.5f + expand;
  float h = e.size.y + expand * 2.f;
  return Box3{Vec3(p.x - hw, p.y - expand, p.z - hw), Vec3(p.x + hw, p.y + h, p.z + hw)};
}

bool projBox(const GameSnapshot& s, const Box3& b, Vec2& tl, Vec2& br) {
  CameraInfo cam = s.camera();
  Vec2 p, mn(1e9f, 1e9f), mx(-1e9f, -1e9f);
  bool any = false;
  for (int i = 0; i < 8; i++) {
    Vec3 c((i & 1) ? b.mx.x : b.mn.x, (i & 2) ? b.mx.y : b.mn.y, (i & 4) ? b.mx.z : b.mn.z);
    if (!cam.worldToScreen(c, p)) continue;
    any = true;
    mn.x = std::min(mn.x, p.x); mn.y = std::min(mn.y, p.y);
    mx.x = std::max(mx.x, p.x); mx.y = std::max(mx.y, p.y);
  }
  if (!any) return false;
  tl = mn; br = mx;
  return true;
}

void drawBox3D(DrawList& dl, const GameSnapshot& s, const Box3& b, uint32_t color, float thickness) {
  CameraInfo cam = s.camera();
  Vec3 c[8];
  for (int i = 0; i < 8; i++)
    c[i] = Vec3((i & 1) ? b.mx.x : b.mn.x, (i & 2) ? b.mx.y : b.mn.y, (i & 4) ? b.mx.z : b.mn.z);
  static const int edges[12][2] = {
    {0,1},{2,3},{4,5},{6,7},   // bottom
    {0,2},{1,3},{4,6},{5,7},   // verticals
    {0,4},{1,5},{2,6},{3,7},   // top
  };
  for (auto& ed : edges) {
    Vec2 a, bb;
    if (cam.worldToScreen(c[ed[0]], a) && cam.worldToScreen(c[ed[1]], bb))
      dl.line(a, bb, color, thickness);
  }
}

// ---------------------------------------------------------------- movement
// Quantize a desired world heading into W/A/S/D presses relative to our current yaw.
void driveKeys(Game& g, const GameSnapshot& s, float desiredYaw) {
  float rel = wrapDegrees(desiredYaw - s.self.yaw);
  auto set = [&](int k, bool on) { g.setKey(k, on); };
  set(keys::K_W, false); set(keys::K_A, false); set(keys::K_S, false); set(keys::K_D, false);
  if (std::fabs(rel) <= 22.5f) { set(keys::K_W, true); }
  else if (std::fabs(rel) >= 157.5f) { set(keys::K_S, true); }
  else if (rel > 0) { // target to our left
    if (rel <= 67.5f) { set(keys::K_W, true); set(keys::K_A, true); }
    else if (rel <= 112.5f) { set(keys::K_A, true); }
    else { set(keys::K_A, true); set(keys::K_S, true); }
  } else {
    if (rel >= -67.5f) { set(keys::K_W, true); set(keys::K_D, true); }
    else if (rel >= -112.5f) { set(keys::K_D, true); }
    else { set(keys::K_D, true); set(keys::K_S, true); }
  }
}
void releaseDriveKeys(Game& g) {
  g.setKey(keys::K_W, false); g.setKey(keys::K_A, false);
  g.setKey(keys::K_S, false); g.setKey(keys::K_D, false);
}

// ---------------------------------------------------------------- misc
Rng& rng() {
  static Rng r((uint32_t)(nowUs() & 0xFFFFFFFFull));
  return r;
}

const std::vector<std::string> kBedBlocks = {
  "white_bed", "orange_bed", "magenta_bed", "light_blue_bed", "yellow_bed", "lime_bed",
  "pink_bed", "gray_bed", "light_gray_bed", "cyan_bed", "purple_bed", "blue_bed",
  "brown_bed", "green_bed", "red_bed", "black_bed"
};

} // namespace grinch::bh
