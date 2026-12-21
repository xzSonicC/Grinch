// GRINCH cross-module managers implementation (see modules/managers.h).
#include "modules/managers.h"
#include "modules/heart_math.h"
#include "core/keys.h"
#include <string>
#include <unordered_map>
#include <vector>
#include <cmath>

namespace grinch::bh {

namespace {
// module whose behavior Client::frame is dispatching right now (null between
// passes): the identity both the swing gate and the hotbar manager key on
const void* g_activeModule = nullptr;
}

// ================================================================ TargetManager
namespace {
struct TgtEntry { uint64_t handle; uint64_t atMs; };
std::vector<TgtEntry> g_registered;          // freshest last
uint64_t g_attacker = 0, g_attackerMs = 0;  // reference TargetTracker state
constexpr uint64_t kRegisterTtlMs = 2000;   // engagement goes stale without refresh
constexpr uint64_t kAttackerTtlMs = 5000;   // reference: forget after 5s
constexpr float kAttackerRange = 15.f;       // reference: forget beyond 15 blocks
constexpr float kCrystalBlame = 5.f;         // reference: players this close to the crystal
int g_lastSelfHurt = 0;                      // our hurtTime last frame (fresh-hit edge)
bool g_hurtByExplosion = false;              // latest fresh hit came from a blast
std::vector<std::pair<uint64_t, Vec3>> g_lastCrystals; // crystals seen last frame
} // namespace

namespace tgt {

void beginFrame(const GameSnapshot& s) {
  uint64_t now = nowMs();
  std::vector<TgtEntry> keep;
  keep.reserve(g_registered.size());
  for (auto& e : g_registered)
    if (now - e.atMs < kRegisterTtlMs && byHandle(s, e.handle)) keep.push_back(e);
  g_registered.swap(keep);
  if (g_attacker) {
    const EntityInfo* a = byHandle(s, g_attacker);
    if (now - g_attackerMs > kAttackerTtlMs || !a || a->dead ||
        s.self.pos.distTo(a->pos) > kAttackerRange)
      g_attacker = 0;
  }
  // fresh hit on us (hurtTime rising): tracked here for every module, not only
  // while Velocity happens to be on (it used to be the only caller)
  if (s.inGame && s.self.hurtTime > g_lastSelfHurt) {
    combat().lastHurtMs = now;
    onSelfHurt(s);
  }
  g_lastSelfHurt = s.inGame ? s.self.hurtTime : 0;
  g_lastCrystals.clear();
  for (auto& e : s.entities)
    if (e.kind == EntKind::Crystal || contains(lower(e.typeName), "tnt")) g_lastCrystals.push_back({e.handle, e.pos});
}

void registerTarget(uint64_t handle) {
  if (!handle) return;
  uint64_t now = nowMs();
  for (auto& e : g_registered)
    if (e.handle == handle) { e.atMs = now; return; } // refresh, keep order
  g_registered.push_back({handle, now});
  if (g_registered.size() > 8) g_registered.erase(g_registered.begin());
}

const EntityInfo* primary(const GameSnapshot& s) {
  // our own last attack is the strongest engagement signal (registerAttack keeps it)
  CombatShared& c = combat();
  if (c.attackHandle && nowMs() - c.attackAtMs < 1500) {
    const EntityInfo* e = byHandle(s, c.attackHandle);
    if (e && !e->dead && isEnemyOf(s, *e, false)) return e;
  }
  for (size_t i = g_registered.size(); i-- > 0; ) { // freshest first
    const EntityInfo* e = byHandle(s, g_registered[i].handle);
    if (e && !e->dead && isEnemyOf(s, *e, false)) return e;
  }
  return nullptr;
}

bool hurtByExplosion() { return g_hurtByExplosion; }

void onSelfHurt(const GameSnapshot& s) {
  g_hurtByExplosion = false;
  // crystal hit (reference: blame the players within 5 blocks of the crystal):
  // a crystal near us last frame that is gone now is the one that exploded
  for (auto& c : g_lastCrystals) {
    if (byHandle(s, c.first) || s.self.pos.distTo(c.second) > 12.f) continue;
    g_hurtByExplosion = true; // a blast source near us just went off
    const EntityInfo* blamed = nullptr;
    float nd = kCrystalBlame;
    for (auto& e : s.entities) {
      if (e.kind != EntKind::Player || !isEnemyOf(s, e, false)) continue;
      float d = e.pos.distTo(c.second);
      if (d <= nd) { nd = d; blamed = &e; }
    }
    if (blamed) { g_attacker = blamed->handle; g_attackerMs = nowMs(); return; }
  }
  // no damage-source in the snapshot: the nearest enemy player inside knockback
  // range is who hit us (single-player: the integrated world has no strangers)
  const EntityInfo* best = nullptr;
  float bestD = 9.f;
  for (auto& e : s.entities) {
    if (e.kind != EntKind::Player || !isEnemyOf(s, e, false)) continue;
    float d = s.self.pos.distTo(e.pos);
    if (d < bestD) { bestD = d; best = &e; }
  }
  if (best) { g_attacker = best->handle; g_attackerMs = nowMs(); }
}

const EntityInfo* attacker(const GameSnapshot& s, uint64_t maxAgeMs) {
  if (!g_attacker || nowMs() - g_attackerMs > maxAgeMs) return nullptr;
  const EntityInfo* a = byHandle(s, g_attacker);
  if (!a || a->dead) return nullptr;
  return a;
}

bool isTarget(const GameSnapshot& s, uint64_t handle) {
  if (!handle) return false;
  const EntityInfo* p = primary(s);
  if (p && p->handle == handle) return true;
  const EntityInfo* a = attacker(s);
  return a && a->handle == handle;
}

} // namespace tgt

// ================================================================ Totem pops
namespace pops {
namespace {
struct PopState { float lastAbs = 0; int pops = 0; uint64_t seenFrame = 0; };
std::unordered_map<uint64_t, PopState> g_pops;
uint64_t g_frame = 0;
}

void track(const GameSnapshot& s) {
  if (!s.inGame) { g_pops.clear(); return; } // world change: reference clears too
  ++g_frame;
  for (auto& e : s.entities) {
    if (e.kind != EntKind::Player) continue;
    PopState& p = g_pops[e.handle];
    if (e.dead || e.health <= 0.f) { p.pops = 0; p.lastAbs = 0; p.seenFrame = g_frame; continue; }
    // Absorption II = 8 absorption; a fresh jump to it while at ~1 HP is a pop
    if (e.absorption >= 7.9f && p.lastAbs < 7.9f && e.health <= 2.5f) p.pops++;
    p.lastAbs = e.absorption;
    p.seenFrame = g_frame;
  }
  for (auto it = g_pops.begin(); it != g_pops.end(); ) // left the world
    if (g_frame - it->second.seenFrame > 600) it = g_pops.erase(it); else ++it;
}

int count(uint64_t handle) {
  auto it = g_pops.find(handle);
  return it == g_pops.end() ? 0 : it->second.pops;
}
} // namespace pops

// ================================================================ Click queue
namespace clickq {
namespace {
struct Click { int slot, button; std::string type; };
std::vector<Click> g_q;
int g_waitTicks = 0;
bool g_wasSprinting = false, g_frozen = false;
const int kMoveKeys[] = { keys::K_W, keys::K_A, keys::K_S, keys::K_D, keys::K_SPACE };

bool movingNow() {
  for (int k : kMoveKeys) if (client().keyDown(k)) return true;
  return false;
}
// give the player their movement back: re-press what is physically still held
void unfreeze(Game& g) {
  if (!g_frozen) return;
  g_frozen = false;
  for (int k : kMoveKeys) if (client().keyDown(k)) g.setKey(k, true);
}
} // namespace

void submit(Game& g, const GameSnapshot& s, int slot, int button, const char* type) {
  if (g_q.empty() && !s.self.sprinting && !movingNow()) { g.clickSlot(slot, button, type); return; }
  if (g_q.empty()) g_wasSprinting = s.self.sprinting;
  g_q.push_back({slot, button, type ? type : "PICKUP"});
  g_waitTicks = 0;
}

bool pending() { return !g_q.empty(); }

void clear(Game& g) { g_q.clear(); g_waitTicks = 0; unfreeze(g); }

void tick(Game& g, const GameSnapshot& s) {
  if (g_q.empty()) return;
  if (!s.inGame) { clear(g); return; }
  if (!g_frozen) { // zero the movement input while clicks wait (sprint drops)
    for (int k : kMoveKeys) g.setKey(k, false);
    g_frozen = true;
  }
  // one held tick so the server has seen a no-move input, then flush
  if (!s.self.sprinting && g_waitTicks >= 1) {
    for (auto& c : g_q) g.clickSlot(c.slot, c.button, c.type.c_str());
    g_q.clear();
    g_waitTicks = 0;
    unfreeze(g);
    if (g_wasSprinting && client().keyDown(keys::K_W)) g.setSprint(true);
    return;
  }
  if (++g_waitTicks > 5) clear(g); // never got a safe tick: drop the batch
}
} // namespace clickq

// ================================================================ RotationManager
namespace rot {
namespace {
struct Request {
  Prio prio; float yaw, pitch, speed, pitchSpeed;
  uint64_t entity = 0; Vec3 offset; float jitter = 0; // optional live anchor
};
Request g_req{};
bool g_has = false;
uint64_t g_lastApplyUs = 0;
} // namespace

void look(float yaw, float pitch, Prio prio, float speed, float pitchSpeed) {
  // same priority: last submission wins (reference RenderBatch last-writer)
  if (!g_has || (uint8_t)prio >= (uint8_t)g_req.prio) {
    g_req = Request{prio, yaw, pitch, speed, pitchSpeed};
    g_has = true;
  }
}

void anchor(uint64_t entity, const Vec3& offset, float yawJitter) {
  if (!g_has) return; // anchors the look submitted just before
  g_req.entity = entity; g_req.offset = offset; g_req.jitter = yawJitter;
}

void write(float yaw, float pitch, Prio prio) {
  // speed 0 = final rotation, no extra smoothing (the module smoothed already)
  look(yaw, pitch, prio, 0.f, 0.f);
}

// Silent scope (reference RotationManager): modules write
//   snap(target); <attack / use / place>; snap(s.self.yaw, s.self.pitch);
// The first snap opens a scope -- the game saves the LIVE rotation and aims the
// action -- and a snap back to the snapshot's own rotation closes it by
// restoring that saved live rotation (never the snapshot's possibly stale one).
// A scope still open at frame end was an intended camera move: committed.
namespace { bool g_silentOpen = false; }

void snap(float yaw, float pitch) {
  Game* g = client().game();
  if (!g) return;
  const PlayerInfo& self = client().snap().self;
  bool toSelf = std::abs(wrapDegrees(yaw - self.yaw)) < 0.01f && std::abs(pitch - self.pitch) < 0.01f;
  if (toSelf) {
    if (g_silentOpen) { g->silentEnd(); g_silentOpen = false; }
    // no scope open: already looking there -- nothing to write
  } else {
    g->silentBegin(yaw, pitch);
    g_silentOpen = true;
  }
  g_has = false; // a snap is the write for this frame; don't smooth on top of it
}

void apply(Game& g, const GameSnapshot& s) {
  // Freecam: the player's rotation is the mouse's way to the camera, a module writing it would steer the view
  Module* fc = client().mm().byId("freecam");
  bool freecam = fc && fc->enabled.load();
  if (g_silentOpen) { // aimed, never restored: keep it
    if (freecam) g.silentEnd(); else g.silentCommit();
    g_silentOpen = false;
  }
  uint64_t now = nowUs();
  if (!g_has) { g_lastApplyUs = now; return; }
  g_has = false;
  if (freecam) { g_lastApplyUs = now; return; }
  float dt = g_lastApplyUs ? std::min(0.1f, (now - g_lastApplyUs) / 1e6f) : 0.016f;
  g_lastApplyUs = now;
  // reference smoothing: 40% of the remaining angle per game tick. Per frame we
  // match that curve exponentially via the module's speed (aim-assist style);
  // speed 0 marks a module-smoothed final rotation, written as-is.
  // pitchSpeed: > 0 own rate, 0 = same as yaw, < 0 = leave the pitch alone
  if (g_req.speed > 0.f) {
    float rateP = g_req.pitchSpeed > 0.f ? g_req.pitchSpeed : (g_req.pitchSpeed < 0.f ? -1.f : g_req.speed);
    if (g_req.entity && g.aimAtEntity(g_req.entity, g_req.offset, g_req.jitter, g_req.speed, rateP)) return; // live, game-side
    if (g.aimToward(g_req.yaw, g_req.pitch, g_req.speed, rateP)) return; // stepped game-side
  }
  float ay = g_req.speed > 0.f ? 1.f - std::exp(-g_req.speed * 2.2f * dt) : 1.f;
  float ap = g_req.pitchSpeed > 0.f ? 1.f - std::exp(-g_req.pitchSpeed * 2.2f * dt)
           : g_req.pitchSpeed < 0.f ? 0.f : ay;
  float ny = s.self.yaw + wrapDegrees(g_req.yaw - s.self.yaw) * ay;
  float np = s.self.pitch + (g_req.pitch - s.self.pitch) * ap;
  np = std::max(-89.f, std::min(89.f, np));
  g.setRotation(ny, np, false);
}

} // namespace rot

// ================================================================ AimManager
namespace atk {
namespace {
// per-acquisition humanized delay (reference: 5-15ms press + 35-55ms window)
std::unordered_map<uint64_t, uint64_t> g_react;
const void* g_lastAttacker = nullptr; // module that made the last shared attack
}

void noteAttack() { g_lastAttacker = g_activeModule; }

namespace { uint64_t g_shieldClaim = 0, g_shieldClaimUntil = 0; }
void claimShield(uint64_t handle, uint64_t forMs) { g_shieldClaim = handle; g_shieldClaimUntil = nowMs() + forMs; }
bool shieldClaimed(uint64_t handle) { return handle == g_shieldClaim && nowMs() < g_shieldClaimUntil; }

namespace {
struct ShieldWatch { int64_t stamp; bool leaks; };
std::unordered_map<uint64_t, ShieldWatch> g_shields; // players with a shield up, this raise

// clearly in front: a hit at the edge of a shield's arc proves nothing
bool meleeFromFront(const GameSnapshot& s, const EntityInfo& e) {
  if (!hearts::isMelee(e.dmgType)) return false;
  const Vec3* at = nullptr;
  if (e.dmgAttacker == s.self.id) at = &s.self.pos;
  else for (auto& a : s.entities) if (a.id == e.dmgAttacker) { at = &a.pos; break; }
  if (!at) return false;
  Vec3 to(at->x - e.pos.x, 0, at->z - e.pos.z);
  float len = std::sqrt(to.x * to.x + to.z * to.z);
  if (len < 0.01f) return false;
  Vec3 look = mcLookDir(e.yaw, 0.f);
  return (to.x * look.x + to.z * look.z) / len > 0.3f;
}
}

void trackShields(const GameSnapshot& s) {
  std::unordered_map<uint64_t, ShieldWatch> keep;
  if (s.inGame) for (auto& e : s.entities) {
    if (e.kind != EntKind::Player || !e.blocking) continue;
    auto it = g_shields.find(e.handle);
    if (it == g_shields.end()) { keep[e.handle] = { e.dmgStamp, false }; continue; }
    ShieldWatch w = it->second;
    if (e.dmgStamp != w.stamp) { // a real shield sends no damage event for a hit it stops
      w.stamp = e.dmgStamp;
      w.leaks = w.leaks || meleeFromFront(s, e);
    }
    keep[e.handle] = w;
  }
  g_shields.swap(keep);
}

bool shieldUp(const EntityInfo& e) {
  if (!e.blocking) return false;
  auto it = g_shields.find(e.handle);
  return it == g_shields.end() || !it->second.leaks;
}

bool shieldBreakerArmed(const GameSnapshot& s) {
  Module* m = client().mm().byId("shield-breaker-3");
  if (!m || !m->enabled.load()) return false;
  for (int i = 0; i < 9; i++)
    if (!s.self.hotbar[i].empty && contains(lower(s.self.hotbar[i].itemName), "_axe")) return true;
  return false;
}

bool moduleHit(Game& g, const GameSnapshot& s, uint64_t handle) {
  Module* m = client().mm().byId("shield-breaker-3");
  const EntityInfo* e = byHandle(s, handle);
  int r = m && m->enabled.load() && m->behavior && e ? m->behavior->takeHit(*m, g, s, *e) : 0;
  if (r == 2) return false;
  if (r == 0) g.attack(handle);
  registerAttack(handle);
  return true;
}

bool mayAttack(uint64_t minGapMs) {
  uint64_t since = nowMs() - lastSwingMs();
  // a module's own same-tick combo (axe -> mace stun slam, shield-drain bursts)
  // passes; different modules take turns, like the hotbar manager's owners
  if (g_activeModule && g_activeModule == g_lastAttacker && since < 2) return true;
  return since >= minGapMs;
}

bool reactionElapsed(uint64_t acquiredMs) {
  if (!acquiredMs) return true;
  auto it = g_react.find(acquiredMs);
  if (it == g_react.end()) {
    if (g_react.size() > 32) g_react.clear(); // stamps are unique per acquisition
    uint64_t delay = 40 + (uint64_t)(rng().next01() * 30.f);
    it = g_react.emplace(acquiredMs, delay).first;
  }
  return nowMs() - acquiredMs >= it->second;
}

} // namespace atk

// ================================================================ InvManager
namespace invq {
namespace {
int g_origSlot = -1;        // the player's real slot before any module switched
int g_wantSlot = -1;       // the slot modules want held
uint64_t g_lastSwitchMs = 0, g_revertAtMs = 0;
const void* g_lastOwner = nullptr; // who switched last (atomic sequences pass owner)
constexpr uint64_t kSwitchGapMs = 100; // one real switch per window ACROSS modules
// the slot we last switched to: the snapshot's hotbarIndex is stale after a
// same-tick switch (and lags a few frames in external mode), so swap -> use ->
// swap-back chains must compare against what we actually set.
int g_setSlot = -1;
uint64_t g_setAtMs = 0;
constexpr uint64_t kSnapshotLagMs = 250;

int heldSlot(const PlayerInfo& p) {
  if (g_setSlot >= 0 && nowMs() - g_setAtMs < kSnapshotLagMs) return g_setSlot;
  return p.hotbarIndex;
}
void doSwitch(Game& g, int slot) {
  g.setHotbar(slot);
  g_setSlot = slot;
  g_setAtMs = nowMs();
}
}

void setActiveModule(const void* module) { g_activeModule = module; }

bool hold(Game& g, const PlayerInfo& p, int slot, uint64_t revertMs, const void* owner) {
  if (slot < 0 || slot > 8) return false;
  if (g_activeModule) owner = g_activeModule; // the real identity beats a stack address
  int cur = heldSlot(p);
  if (g_origSlot < 0) g_origSlot = cur; // captured once per hold
  g_wantSlot = slot;
  g_revertAtMs = nowMs() + revertMs;
  if (cur == slot) return true; // already holding it
  bool sameOwner = owner && owner == g_lastOwner;
  if (!sameOwner && nowMs() - g_lastSwitchMs < kSwitchGapMs) return false; // someone else's window
  doSwitch(g, slot);
  g_lastSwitchMs = nowMs();
  g_lastOwner = owner;
  return true;
}

void release(Game& g, const PlayerInfo& p) {
  if (g_origSlot < 0) return;
  if (g_origSlot < 9 && heldSlot(p) != g_origSlot) doSwitch(g, g_origSlot);
  g_origSlot = -1; g_wantSlot = -1; g_revertAtMs = 0;
}

void keep() { g_origSlot = -1; g_wantSlot = -1; g_revertAtMs = 0; }

int originalSlot() { return g_origSlot; }
int wantedSlot() { return g_wantSlot; }

void housekeep(Game& g, const GameSnapshot& s) {
  if (g_setSlot >= 0 && s.self.hotbarIndex == g_setSlot) g_setSlot = -1; // snapshot caught up
  // auto-revert lapsed holds: every module that wanted the slot stopped asking
  if (g_origSlot >= 0 && g_revertAtMs && nowMs() > g_revertAtMs)
    release(g, s.self);
  (void)g_wantSlot;
}

} // namespace invq

} // namespace grinch::bh
