// GRINCH movement behaviors (5 modules): bridge-assist, strafe, timer, fake-lag, sprint.
#include "modules/helpers.h"
#include "modules/managers.h"
#include <cmath>

namespace grinch::bh {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

// ================================================================ Bridge Assist
namespace {
struct BridgeAssistB : Behavior {
  bool sneaking_ = false;
  void release(Game& game) {
    if (sneaking_) { game.setKey(keys::K_LEFT_SHIFT, false); sneaking_ = false; }
  }
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { release(game); return; }
    if (!snap.inGame || snap.onScreen || client().gameplayPaused()) { release(game); return; }

    // the reference FastBridge gates: only assist while actually bridging
    if (!snap.self.holdingBlock) { release(game); return; } // blocks in hand
    bool blatant = m.enumVal("bridge-assist-mode") == "Blatant";
    if (!blatant && snap.self.pitch < 70.f) { release(game); return; } // looking down the edge
    if (m.bval("bridge-assist-require-sneak") && !snap.self.sneaking) { release(game); return; }
    if (m.bval("bridge-assist-ground-check") && !snap.self.onGround) { release(game); return; }

    // extrapolate where we will be; the reference checks the 3 blocks under that column
    float ahead = blatant ? 0.45f : 0.25f;
    ahead += m.fval("bridge-assist-edge-offset");
    Vec3 next = snap.self.pos + snap.self.velocity * ahead;
    bool floor = game.blockAt(Vec3(snap.self.pos.x, snap.self.pos.y - 1.2f, snap.self.pos.z));
    for (int i = 1; i <= 3 && !floor; i++) // any solid within 3 below -> still safe
      floor = game.blockAt(Vec3(next.x, snap.self.pos.y - 0.2f - (float)i, next.z));
    bool moving = snap.self.velocity.length() > 0.03f;
    bool want = moving && !floor;
    if (want != sneaking_) {
      game.setKey(keys::K_LEFT_SHIFT, want);
      sneaking_ = want;
    }
  }
  void onDisable(Module&) override {
    if (Game* g = client().game()) g->setKey(keys::K_LEFT_SHIFT, false);
    sneaking_ = false;
  }
};
REGISTER_BEHAVIOR(BridgeAssistB, "bridge-assist");
} // namespace

// ================================================================ Strafe
namespace {
struct StrafeB : Behavior {
  KeyEdge key_;
  bool active_ = false;
  uint64_t targetHandle_ = 0;
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { stop(game); return; }
    if (!snap.inGame || snap.onScreen || client().gameplayPaused()) { stop(game); return; }

    int k = m.kval("strafe-strafe-key");
    bool keyOk = k == 0 || key_.held(k);
    if (!keyOk) { stop(game); return; }
    if (m.bval("strafe-weapons-only") && !holdingWeaponX(snap)) { stop(game); return; }
    if (m.bval("strafe-require-click") && !client().mouseDown(0)) { stop(game); return; }
    if (m.bval("strafe-combo-mode") && combat().comboHits < 1) { stop(game); return; }

    // consensus first: orbit whoever the aim modules are already fighting (the
    // reference TargetManager's shared target), fall back to our own pick so
    // strafe still works alone. Either way we register it back so everyone
    // agrees on one opponent.
    const EntityInfo* t = tgt::primary(snap);
    if (!t || t->kind != EntKind::Player || snap.self.pos.distTo(t->pos) > 8.f)
      t = bestTarget(snap, "Players", 8.f, 180.f, true, targetHandle_);
    if (!t) { stop(game); return; }
    tgt::registerTarget(t->handle);
    targetHandle_ = t->handle;
    active_ = true;

    // orbit: tangent direction around the target, corrected to keep the wanted distance
    Vec3 to = t->pos - snap.self.pos;
    to.y = 0;
    float d = to.length();
    if (d < 0.1f) return;
    Vec3 fwd = to / d;                                   // towards target
    Vec3 tangent = Vec3(-fwd.z, 0, fwd.x);              // perpendicular (counter-clockwise orbit)
    float keep = m.fval("strafe-distance");
    float radial = d > keep + 0.5f ? 1.f : (d < keep - 0.5f ? -1.f : 0.f);
    Vec3 dir = tangent + fwd * radial * 0.8f;
    if (dir.length() < 0.01f) return;
    dir = dir.normalized();
    float yaw = std::atan2(-dir.x, dir.z) * 57.2957795f;
    driveKeys(game, snap, yaw);
  }
  void stop(Game& game) {
    if (active_) { releaseDriveKeys(game); active_ = false; }
    targetHandle_ = 0;
  }
  void onDisable(Module&) override {
    if (Game* g = client().game()) { releaseDriveKeys(*g); }
    active_ = false;
    targetHandle_ = 0;
  }
};
REGISTER_BEHAVIOR(StrafeB, "strafe");
} // namespace

// ================================================================ Timer
namespace {
struct TimerB : Behavior {
  KeyEdge freezeKey_;
  float applied_ = -1.f;
  void apply(Game& game, float rate) {
    if (rate != applied_) { game.setTimer(rate); applied_ = rate; }
  }
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) { apply(game, 1.f); return; }
    int fk = m.kval("timer-freeze-key");
    if (fk && freezeKey_.held(fk)) { apply(game, 0.05f); return; } // freeze the world
    bool ok = true;
    if (m.bval("timer-require-movement") && snap.self.velocity.length() < 0.05f) ok = false;
    if (m.bval("timer-require-fall") && snap.self.velocity.y > -0.08f) ok = false;
    if (m.bval("timer-require-damage") && snap.self.hurtTime == 0) ok = false;
    if (m.bval("timer-require-lag") && !fakeLagging()) ok = false;
    apply(game, ok ? m.fval("timer-speed") : 1.f);
  }
  void onDisable(Module&) override {
    if (Game* g = client().game()) g->setTimer(1.f);
    applied_ = -1.f;
  }
};
REGISTER_BEHAVIOR(TimerB, "timer");
} // namespace

// ================================================================ Fake Lag
namespace {
struct FakeLagB : Behavior {
  KeyEdge lagKey_;
  bool toggleState_ = false;
  bool lagging_ = false;
  uint64_t lagStartMs_ = 0;
  uint64_t holdUntilMs_ = 0;
  uint64_t ticksLagged_ = 0;
  uint64_t lastFlush_ = 0;
  float prevDist_ = 1e9f;
  std::vector<Vec3> crumbs_;
  Vec3 lastCrumbPos_;
  float lagChokeMin_ = 350.f, lagChokeMax_ = 800.f; // [Choke min, Choke max] window
  uint64_t rangeChokeMs_ = 0; // rolled [Range Choke] cap for range-based holds
  void setLag(Game& game, bool on) {
    if (on != lagging_) {
      lagging_ = on;
      setFakeLagging(on);
      if (on) {
        lagStartMs_ = nowMs();
        // the reference: hold duration is randomized and re-rolled on every flush
        double cmin = (double)lagChokeMin_, cmax = (double)lagChokeMax_;
        if (cmax <= cmin) { cmin = 350.0; cmax = 800.0; } // fallback window
        holdUntilMs_ = lagStartMs_ + (uint64_t)rng().range(cmin, cmax);
      }
      game.holdFakeLag(on);
    }
  }
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { setLag(game, false); return; }
    if (!snap.inGame) { setLag(game, false); return; }
    uint64_t now = nowMs();
    lagChokeMin_ = m.fval("fake-lag-choke-min");
    lagChokeMax_ = m.fval("fake-lag-choke-max");

    std::string mode = m.enumVal("fake-lag-mode");
    bool want = false;
    if (mode == "Static") want = true;
    else if (mode == "Hold") want = m.kval("fake-lag-lag-key") && lagKey_.held(m.kval("fake-lag-lag-key"));
    else if (mode == "Toggle") {
      if (m.kval("fake-lag-lag-key") && lagKey_.pressed(m.kval("fake-lag-lag-key"))) toggleState_ = !toggleState_;
      want = toggleState_;
    } else if (mode == "Proximity") {
      // the reference "Ranged": desync only while the enemy is closing the distance on us
      const EntityInfo* t = bestTarget(snap, "Players", 10.f, m.fval("fake-lag-target-fov"), true);
      if (t) {
        float d = distTo(snap, *t);
        // inside the [Lag Range min, Lag Range max] band AND approaching/stationary
        want = d >= m.fval("fake-lag-lag-range-min") && d <= m.fval("fake-lag-lag-range-max") &&
               d <= prevDist_ + 0.05f;
        prevDist_ = d;
      } else {
        want = false;
        prevDist_ = 1e9f;
      }
    } else if (mode == "Anti-Combo") {
      want = snap.self.hurtTime > 0 || (now - combat().lastHurtMs < 1500);
    }
    if (m.bval("fake-lag-weapons-only") && !holdingWeaponX(snap)) want = false;

    // the reference "Timed": hold packets for a randomized duration, flush, hold again
    if (mode == "Static" && lagging_ && now >= holdUntilMs_) want = false;

    // flush conditions
    if (m.bval("fake-lag-flush-on-hit") && combat().attackAtMs > lastFlush_) {
      lastFlush_ = combat().attackAtMs;
      want = false;
    }
    if (m.bval("fake-lag-flush-on-damage") && snap.self.hurtTime > 0) want = false;

    // tick limit
    if (lagging_) ticksLagged_++;
    if (ticksLagged_ > (uint64_t)m.fval("fake-lag-limit")) { want = false; ticksLagged_ = 0; }

    // range-based holds are capped by a rolled [Range Choke min, max] window
    if (mode == "Proximity" && lagging_) {
      if (!rangeChokeMs_)
        rangeChokeMs_ = lagStartMs_ + (uint64_t)rng().range((double)m.fval("fake-lag-range-choke-min"),
                                                            (double)m.fval("fake-lag-range-choke-max"));
      if (now >= rangeChokeMs_) { want = false; rangeChokeMs_ = 0; }
    } else {
      rangeChokeMs_ = 0;
    }

    // legit mode: pulse the lag like a bad connection
    if (m.bval("fake-lag-legit-mode") && want) {
      uint64_t phase = (now - lagStartMs_) % 300;
      want = phase < 200;
    }

    setLag(game, want);

    // breadcrumbs
    if (m.bval("fake-lag-breadcrumbs") && lagging_) {
      if ((lastCrumbPos_ - snap.self.pos).length() > 0.8f) {
        crumbs_.push_back(snap.self.pos);
        lastCrumbPos_ = snap.self.pos;
        if (crumbs_.size() > 40) crumbs_.erase(crumbs_.begin());
      }
    }
  }
  void onDisable(Module&) override {
    if (Game* g = client().game()) { g->holdFakeLag(false); }
    lagging_ = false;
    toggleState_ = false;
    ticksLagged_ = 0;
    setFakeLagging(false);
  }
  void draw2D(Module& m, const GameSnapshot& snap, DrawList& dl) override {
    if (!m.enabled.load() || !m.bval("fake-lag-breadcrumbs")) return;
    Vec2 prev;
    bool has = false;
    for (auto& p : crumbs_) {
      Vec2 sp;
      if (w2s(snap, p, sp)) {
        if (has) dl.line(prev, sp, 0x66C131DAu, 1.5f);
        prev = sp;
        has = true;
      } else has = false;
    }
  }
};
REGISTER_BEHAVIOR(FakeLagB, "fake-lag");
} // namespace

// ================================================================ Sprint
namespace {
struct SprintB : Behavior {
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame || snap.onScreen || client().gameplayPaused()) return;
    if (snap.self.sneaking || snap.self.inWater) return;
    bool moving = client().keyDown(keys::K_W) || client().keyDown(keys::K_A) ||
                  client().keyDown(keys::K_S) || client().keyDown(keys::K_D);
    if (moving && !snap.self.sprinting) game.setSprint(true);
  }
};
REGISTER_BEHAVIOR(SprintB, "sprint");
} // namespace

} // namespace grinch::bh
