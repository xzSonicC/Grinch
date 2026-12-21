// GRINCH utility behaviors (11 modules): anti-bot, chest-stealer, fast-place, block-in,
// auto-soup, macros, auto-item, right-clicker, fast-break, refill, auto-totem.
#include "modules/helpers.h"
#include "modules/managers.h"
#include <cmath>
#include <unordered_map>

namespace grinch::bh {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

// Hotbar slot holding an item whose registry name contains `needle` (-1 = none).
static int findHotbar(const PlayerInfo& p, const char* needle) {
  for (int i = 0; i < 9; i++)
    if (!p.hotbar[i].empty && contains(p.hotbar[i].itemName, needle)) return i;
  return -1;
}
static int findHotbarAny(const PlayerInfo& p, const char* const* needles, int n) {
  for (int k = 0; k < n; k++) {
    int i = findHotbar(p, needles[k]);
    if (i >= 0) return i;
  }
  return -1;
}
static int emptyHotbarSlot(const PlayerInfo& p) {
  for (int i = 0; i < 9; i++) if (p.hotbar[i].empty) return i;
  return -1;
}

// ================================================================ Anti-Bot
namespace {
struct AntiBotB : Behavior {
  struct Track {
    bool everNotInvisible = false, everMoved = false, everGround = false;
    Vec3 firstPos; bool hasPos = false;
    Vec3 lastPos;            // for counting position updates (Packet validation)
    int moveUpdates = 0;
    bool validated = false;  // reference TargetManager set: once in, stays in
    uint64_t firstSeenMs = 0;
    uint64_t lastSeenMs = 0;
  };
  std::unordered_map<uint64_t, Track> tracks_;

  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    (void)game;
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    uint64_t now = nowMs();
    for (auto& e : snap.entities) {
      if (e.kind != EntKind::Player || e.dead) continue;
      Track& t = tracks_[e.handle];
      t.lastSeenMs = now;
      if (!t.hasPos) { t.firstPos = t.lastPos = e.pos; t.hasPos = true; t.firstSeenMs = now; }
      if (!t.everNotInvisible && !e.invisible) t.everNotInvisible = true;
      if (!t.everMoved && (e.pos - t.firstPos).length() > 0.3f) t.everMoved = true;
      if (!t.everGround && e.onGround) t.everGround = true;

      bool inList = false;
      for (auto& n : snap.playerNames)
        if (lower(n) == lower(e.name)) { inList = true; break; }

      // ---- reference AntiBot + TargetManager: with Anti-Bot on, a player is a
      // valid target only once validated, and any veto (UUID / TabList / Ping)
      // rejects it outright.
      // Packet: the reference counts EntityPositionS2CPackets per player (the
      // server really ticks it). Packets aren't visible here, so validation is
      // N observed position updates -- or a real-account tab entry held for 3s,
      // so standing-still players still validate.
      if (t.hasPos && (e.pos - t.lastPos).length() > 0.01f) t.moveUpdates++;
      t.lastPos = e.pos;
      int ageMs = e.ageTicks * 50;
      if (m.bval("anti-bot-mode-packet") && !t.validated &&
          (t.moveUpdates >= (int)m.fval("anti-bot-validation-threshold") ||
           (e.inTab && e.uuidVersion == 4 && ageMs >= 3000)))
        t.validated = true;
      bool veto = false;
      if (m.bval("anti-bot-mode-uuid") && e.uuidVersion >= 0 && e.uuidVersion != 4) veto = true; // incl. nil UUID (0)
      if (!veto && m.bval("anti-bot-mode-tablist") && !e.inTab && ageMs >= (int)m.fval("anti-bot-tab-list-grace"))
        veto = true;
      if (!veto && m.bval("anti-bot-mode-ping") && e.inTab && (e.tabGameMode == 0 || e.tabGameMode == 2) &&
          e.tabLatency == 0 && ageMs >= (int)m.fval("anti-bot-ping-grace"))
        veto = true; // survival/adventure at exactly 0 ms: a server-side fake

      bool bot = veto || !t.validated;
      if (m.bval("anti-bot-always-invisible") && !t.everNotInvisible) bot = true;
      if (m.bval("anti-bot-always-stationary") && !t.everMoved) bot = true;
      if (m.bval("anti-bot-never-on-ground") && !t.everGround) bot = true;
      // the reference TabList: only flag after a grace period so fresh spawns aren't marked
      if (m.bval("anti-bot-not-in-player-list") && !inList && now - t.firstSeenMs >= 1000) bot = true;
      setBotMark(e.handle, bot);
    }
    // prune players that left the level
    for (auto it = tracks_.begin(); it != tracks_.end(); )
      if (now - it->second.lastSeenMs > 30000) it = tracks_.erase(it);
      else ++it;
  }
};
REGISTER_BEHAVIOR(AntiBotB, "anti-bot");
} // namespace

// ================================================================ Chest Stealer
namespace {
struct ChestStealerB : Behavior {
  uint64_t nextClickMs_ = 0;
  int stolen_ = 0;
  int lastSig_ = -1, stallClicks_ = 0;

  static bool isChestLike(int menuSize) { return menuSize == 63 || menuSize == 90; } // 27/54 slots + player inv

  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { stolen_ = 0; stallClicks_ = 0; return; }
    if (snap.openContainerId < 0 || snap.openContainerSize <= 0) { stolen_ = 0; stallClicks_ = 0; return; }

    int size = snap.openContainerSize;
    if (m.bval("chest-stealer-check-title") && !isChestLike(size)) return;
    int end = size - 36; // container part (rest is the player inventory)
    if (end <= 0 || (int)snap.containerSlots.size() < end) return;

    uint64_t now = nowMs();
    if (now < nextClickMs_) return;

    int sig = 0;
    for (int i = 0; i < end; i++) if (!snap.containerSlots[i].empty) sig += 1 + snap.containerSlots[i].count;
    if (sig != lastSig_) { lastSig_ = sig; stallClicks_ = 0; }

    int maxBlocks = (int)m.fval("chest-stealer-max-blocks"); // 0 = unlimited
    for (int i = 0; i < end; i++) {
      const ItemStackInfo& st = snap.containerSlots[i];
      if (st.empty) continue;
      if (maxBlocks > 0 && stolen_ >= maxBlocks) { game.closeScreen(); return; }
      game.clickSlot(i, 0, "QUICK_MOVE");
      stolen_ += st.count;
      if (++stallClicks_ > 10) { game.closeScreen(); stallClicks_ = 0; } // inventory full / nothing moves
      // the reference: the per-item delay is re-randomized after every steal (+/-40% of the window)
      float base = 125.f - m.fval("chest-stealer-speed") * 12.5f;
      double d = base + rng().range(-base * 0.4, base * 0.4);
      nextClickMs_ = now + (uint64_t)std::max(0.0, d);
      return; // one stack per interval, re-read the fresh menu next frame
    }
    game.closeScreen(); // chest drained
    stolen_ = 0;
    stallClicks_ = 0;
  }
};
REGISTER_BEHAVIOR(ChestStealerB, "chest-stealer");
} // namespace

// ================================================================ Fast Place
namespace {
struct FastPlaceB : Behavior {
  uint64_t nextRollMs_ = 0;
  int cur_ = 0;
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    uint64_t now = nowMs();
    // the reference: right-click delay randomized in a window, re-applied every tick
    // (vanilla resets the field to 4 after every placement)
    if (now >= nextRollMs_) {
      nextRollMs_ = now + 90;
      cur_ = rng().irange(0, 2);
    }
    game.setRightClickDelay(cur_);
  }
  void onDisable(Module&) override {
    if (Game* g = client().game()) g->setRightClickDelay(4);
  }
};
REGISTER_BEHAVIOR(FastPlaceB, "fast-place");
} // namespace

// ================================================================ Block-in
namespace {
struct BlockInB : Behavior {
  enum class St { Idle, Run } st_ = St::Idle;
  KeyEdge key_;
  std::vector<Vec3> cells_;   // block coords of cells to fill
  int idx_ = 0;
  uint64_t nextPlaceMs_ = 0;
  float startYaw_ = 0, startPitch_ = 0;
  bool aimed_ = false;

  static bool solid(Game& game, const Vec3& cell) { // cell = block coords
    return game.blockAt(Vec3(cell.x + 0.5f, cell.y + 0.5f, cell.z + 0.5f));
  }
  // Click data for placing INTO an empty cell: (hit point, neighbor block, face dir).
  static bool placeVia(Game& game, const Vec3& c, Vec3& hit, Vec3& bp, int& dir) {
    if (solid(game, Vec3(c.x, c.y - 1, c.z))) { // floor below -> click its top face
      hit = Vec3(c.x + 0.5f, c.y, c.z + 0.5f);
      bp = Vec3(c.x, c.y - 1, c.z);
      dir = 1 /*UP*/;
      return true;
    }
    static const int dx[4] = {-1, 1, 0, 0}, dz[4] = {0, 0, -1, 1};
    static const int face[4] = {5 /*EAST*/, 4 /*WEST*/, 3 /*SOUTH*/, 2 /*NORTH*/};
    for (int i = 0; i < 4; i++) {
      Vec3 n(c.x + dx[i], c.y, c.z + dz[i]);
      if (solid(game, n)) {
        hit = Vec3(c.x + 0.5f, c.y + 0.5f, c.z + 0.5f) - Vec3(dx[i] * 0.5f, 0, dz[i] * 0.5f);
        bp = n;
        dir = face[i];
        return true;
      }
    }
    if (solid(game, Vec3(c.x, c.y + 1, c.z))) { // ceiling above -> click its bottom face
      hit = Vec3(c.x + 0.5f, c.y + 1.f, c.z + 0.5f);
      bp = Vec3(c.x, c.y + 1, c.z);
      dir = 0 /*DOWN*/;
      return true;
    }
    return false;
  }
  // Nearest bed block around us (small one-shot scan on trigger).
  static Vec3 findBed(Game& game, const GameSnapshot& snap) {
    Vec3 self = snap.self.pos;
    Vec3 best; float bestD = 1e9f;
    for (int dx = -7; dx <= 7; dx++)
      for (int dz = -7; dz <= 7; dz++)
        for (int dy = -2; dy <= 2; dy++) {
          Vec3 c(std::floor(self.x) + dx, std::floor(self.y) + dy, std::floor(self.z) + dz);
          if (game.blockIndexAt(Vec3(c.x + 0.5f, c.y + 0.5f, c.z + 0.5f), kBedBlocks) < 0) continue;
          float d = Vec3(c.x + 0.5f, c.y, c.z + 0.5f).distTo(self);
          if (d < bestD) { bestD = d; best = c; }
        }
    return best;
  }
  void buildRing(const Vec3& base) {
    cells_.clear();
    static const int dx[4] = {-1, 1, 0, 0}, dz[4] = {0, 0, -1, 1};
    for (int level = 0; level < 2; level++) // feet + head height
      for (int i = 0; i < 4; i++)
        cells_.push_back(Vec3(base.x + dx[i], base.y + level, base.z + dz[i]));
  }
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { reset(game, m); return; }
    if (!snap.inGame || snap.onScreen || client().gameplayPaused()) { reset(game, m); return; }

    if (st_ == St::Idle) {
      int k = m.kval("block-in-key");
      if (!k || !key_.pressed(k)) return;
      if (!snap.self.holdingBlock) { client().notify("Block-in: hold a block first", 0xCCFF5A5Au); return; }

      Vec3 base;
      bool have = false;
      if (m.bval("block-in-bed-finder")) {
        Vec3 bed = findBed(game, snap);
        if (bed.x != 0.f || bed.y != 0.f || bed.z != 0.f) { base = bed; have = true; }
      }
      if (!have) { // cage the nearest enemy
        const EntityInfo* t = bestTarget(snap, "Players", 6.f, 180.f, true);
        if (!t) { client().notify("Block-in: no target", 0xCCFF5A5Au); return; }
        base = Vec3(std::floor(t->pos.x), std::floor(t->pos.y), std::floor(t->pos.z));
      }
      buildRing(base);
      idx_ = 0;
      startYaw_ = snap.self.yaw;
      startPitch_ = snap.self.pitch;
      aimed_ = m.bval("block-in-center-crosshair");
      st_ = St::Run;
      return;
    }

    // ---- running: lock movement while blocking in
    if (m.bval("block-in-lock-input")) {
      game.setKey(keys::K_W, false); game.setKey(keys::K_A, false);
      game.setKey(keys::K_S, false); game.setKey(keys::K_D, false);
    }

    // skip cells that are already solid / have no face to click
    while (idx_ < (int)cells_.size()) {
      Vec3 hit, bp; int dir;
      if (!solid(game, cells_[idx_]) && placeVia(game, cells_[idx_], hit, bp, dir)) break;
      idx_++;
    }
    if (idx_ >= (int)cells_.size()) { reset(game, m); return; }

    uint64_t now = nowMs();
    if (now < nextPlaceMs_) return;
    Vec3 hit, bp; int dir;
    placeVia(game, cells_[idx_], hit, bp, dir);

    if (aimed_) { // turn toward the face we are about to click
      float ty, tp;
      anglesTo(snap.self.eye, hit, ty, tp);
      float dy = wrapDegrees(ty - snap.self.yaw);
      float dp = tp - snap.self.pitch;
      float step = std::max(1.f, m.fval("block-in-speed")) * 0.75f; // degrees per frame
      if (std::fabs(dy) > 2.5f || std::fabs(dp) > 2.5f) {
        dy = std::max(-step, std::min(step, dy));
        dp = std::max(-step, std::min(step, dp));
        // our own per-frame step; Critical so aim assist can't drag us off the face
        rot::write(snap.self.yaw + dy, snap.self.pitch + dp, rot::Prio::Critical);
        return; // place on the next frames once aimed
      }
    }
    game.useItemOn(hit, bp, dir);
    idx_++;
    nextPlaceMs_ = now + (uint64_t)(m.fval("block-in-place-delay") * 50.f);
  }
  void reset(Game& game, Module& m) {
    if (st_ == St::Run) {
      if (aimed_ && m.bval("block-in-center-crosshair"))
        rot::write(startYaw_, startPitch_, rot::Prio::Critical);
    }
    st_ = St::Idle;
    cells_.clear();
    idx_ = 0;
  }
  void onDisable(Module& m) override {
    if (Game* g = client().game()) reset(*g, m);
    else { st_ = St::Idle; cells_.clear(); idx_ = 0; }
  }
};
REGISTER_BEHAVIOR(BlockInB, "block-in");
} // namespace

// ================================================================ Auto Soup
namespace {
struct AutoSoupB : Behavior {
  enum class St { Idle, Fetch, Switch, Eat, Drop, Restore } st_ = St::Idle;
  KeyEdge key_;
  int prevSlot_ = -1;
  uint64_t t_ = 0;
  float healthAt_ = 0;
  bool sawUsing_ = false;
  bool isSoup(const ItemStackInfo& s) { return !s.empty && (contains(s.itemName, "stew") || contains(s.itemName, "soup")); }

  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { cancel(game); return; }
    if (!snap.inGame) { cancel(game); return; }

    if (st_ == St::Idle) {
      if (snap.onScreen || client().gameplayPaused()) return;
      bool want = m.enumVal("auto-soup-mode") == "Automatic"
                    ? snap.self.health + snap.self.absorption <= m.fval("auto-soup-min-health")
                    : (m.kval("auto-soup-key") != 0 && key_.pressed(m.kval("auto-soup-key")));
      if (!want) return;
      int slot = findHotbar(snap.self, "stew");
      if (slot < 0) slot = findHotbar(snap.self, "soup");
      if (slot >= 0) {
        // through the shared hotbar manager: retries while another module's switch window is open
        if (!invq::hold(game, snap.self, slot, 3600000)) return;
        prevSlot_ = slot; // flag: we hold a slot until Restore
        st_ = St::Switch;
        t_ = nowMs() + 60;
        return;
      }
      // pull one from the main inventory first
      for (int j = 0; j < 27; j++) {
        if (!isSoup(snap.self.mainInv[j])) continue;
        game.clickSlot(9 + j, 0, "QUICK_MOVE"); // -> first empty hotbar slot
        st_ = St::Fetch;
        t_ = nowMs() + 150;
        return;
      }
      return;
    }
    uint64_t now = nowMs();
    switch (st_) {
      case St::Fetch:
        if (now < t_) return;
        st_ = St::Idle; // hotbar refreshed; re-trigger next frame
        return;
      case St::Switch:
        if (now < t_) return;
        healthAt_ = snap.self.health + snap.self.absorption;
        sawUsing_ = false;
        game.setKey(keys::K_MOUSE_RIGHT, true); // hold use: soup takes ~1.6s to eat
        st_ = St::Eat;
        t_ = now + 2600;
        return;
      case St::Eat: {
        if (snap.self.usingItem) sawUsing_ = true;
        bool healed = snap.self.health + snap.self.absorption > healthAt_ + 0.5f;
        if ((sawUsing_ && !snap.self.usingItem) || healed || now >= t_) {
          game.setKey(keys::K_MOUSE_RIGHT, false);
          t_ = now + 150;
          st_ = St::Drop;
        }
        return;
      }
      case St::Drop:
        if (now < t_) return;
        if (m.bval("auto-soup-drop-bowls")) game.dropHeld(false); // the empty bowl
        st_ = St::Restore;
        return;
      case St::Restore:
        if (prevSlot_ >= 0) invq::release(game, snap.self);
        prevSlot_ = -1;
        st_ = St::Idle;
        return;
      default: break;
    }
  }
  void cancel(Game& game) {
    if (st_ == St::Eat) game.setKey(keys::K_MOUSE_RIGHT, false);
    if (st_ != St::Idle && prevSlot_ >= 0) invq::release(game, client().snap().self);
    prevSlot_ = -1;
    st_ = St::Idle;
  }
  void onDisable(Module&) override { if (Game* g = client().game()) cancel(*g); }
};
REGISTER_BEHAVIOR(AutoSoupB, "auto-soup");
} // namespace

// ================================================================ Macros
namespace {
struct MacrosB : Behavior {
  enum class St { Idle, Switch, Use, Rod, Restore } st_ = St::Idle;
  KeyEdge projKey_, pearlKey_, headKey_, gappleKey_, potionKey_;
  int prevSlot_ = -1;
  int wantSlot_ = -1; bool wantHold_ = false; uint64_t wantUntil_ = 0; // switch awaiting the manager
  uint64_t t_ = 0, holdUntil_ = 0;
  bool holding_ = false, sawUsing_ = false;
  float healthAt_ = 0;
  int rodPhase_ = 0;

  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { cancel(game); return; }
    if (!snap.inGame) { cancel(game); return; }

    if (st_ == St::Idle) {
      if (snap.onScreen || client().gameplayPaused()) return;
      bool holdingRod = contains(snap.self.heldName, "fishing_rod");

      // rod macro: any macro key while holding the rod -> cast, wait, reel
      int anyKey[5] = {m.kval("macros-projectile"), m.kval("macros-pearl"),
                        m.kval("macros-golden-head"), m.kval("macros-golden-apple"),
                        m.kval("macros-health-potion")};
      for (int k : anyKey)
        if (k && holdingRod && projKey_.pressed(k)) {
          rodPhase_ = 0;
          game.useItem(); // cast
          t_ = nowMs() + (uint64_t)m.fval("macros-rod"); // reel delay
          st_ = St::Rod;
          return;
        }

      int slot = -1; bool hold = false; float holdMs = 1700;
      if (m.kval("macros-projectile") && projKey_.pressed(m.kval("macros-projectile"))) {
        const char* ns[3] = {"fire_charge", "snowball", "egg"};
        slot = findHotbarAny(snap.self, ns, 3);
      } else if (m.kval("macros-pearl") && pearlKey_.pressed(m.kval("macros-pearl"))) {
        slot = findHotbar(snap.self, "ender_pearl");
      } else if (m.kval("macros-golden-head") && headKey_.pressed(m.kval("macros-golden-head"))) {
        slot = findHotbar(snap.self, "golden_head");
        if (slot >= 0) hold = true;
      } else if (m.kval("macros-golden-apple") && gappleKey_.pressed(m.kval("macros-golden-apple"))) {
        slot = findHotbar(snap.self, "golden_apple");
        hold = true;
      } else if (m.kval("macros-health-potion") && potionKey_.pressed(m.kval("macros-health-potion"))) {
        if (snap.self.health >= m.fval("macros-min-health")) return; // only when hurt enough
        slot = findHotbar(snap.self, "potion");
        hold = true;
      }
      if (slot >= 0) { wantSlot_ = slot; wantHold_ = hold; wantUntil_ = nowMs() + 300; }
      if (wantSlot_ < 0) return;
      // the key edge is gone after this frame: keep the request alive while the
      // shared hotbar manager's switch window is busy (another module just swapped)
      if (nowMs() > wantUntil_) { wantSlot_ = -1; return; }
      if (!invq::hold(game, snap.self, wantSlot_, 3600000)) return;
      prevSlot_ = wantSlot_; // flag: we hold a slot until Restore
      holding_ = wantHold_;
      wantSlot_ = -1;
      st_ = St::Switch;
      t_ = nowMs() + 60; // let the server register the hotbar switch
      return;
    }

    uint64_t now = nowMs();
    switch (st_) {
      case St::Switch:
        if (now < t_) return;
        if (holding_) {
          healthAt_ = snap.self.health + snap.self.absorption;
          sawUsing_ = false;
          game.setKey(keys::K_MOUSE_RIGHT, true);
          st_ = St::Use;
          holdUntil_ = now + 1800;
        } else {
          game.useItem(); // throw pearl / fireball / egg
          st_ = St::Restore;
          t_ = now + 120;
        }
        return;
      case St::Use:
        if (snap.self.usingItem) sawUsing_ = true;
        if ((sawUsing_ && !snap.self.usingItem) || snap.self.health + snap.self.absorption > healthAt_ + 0.5f || now >= holdUntil_) {
          game.setKey(keys::K_MOUSE_RIGHT, false);
          st_ = St::Restore;
          t_ = now + 120;
        }
        return;
      case St::Rod:
        if (now < t_) return;
        game.useItem(); // reel
        st_ = St::Idle;
        return;
      case St::Restore:
        if (now < t_) return;
        if (prevSlot_ >= 0) invq::release(game, snap.self);
        prevSlot_ = -1;
        holding_ = false;
        st_ = St::Idle;
        return;
      default: break;
    }
  }
  void cancel(Game& game) {
    if (st_ == St::Use) game.setKey(keys::K_MOUSE_RIGHT, false);
    if (st_ != St::Idle && st_ != St::Rod && prevSlot_ >= 0) invq::release(game, client().snap().self);
    prevSlot_ = -1;
    holding_ = false;
    st_ = St::Idle;
  }
  void onDisable(Module&) override { if (Game* g = client().game()) cancel(*g); }
};
REGISTER_BEHAVIOR(MacrosB, "macros");
} // namespace

// ================================================================ Auto Item
namespace {
struct AutoItemB : Behavior {
  uint64_t mineSinceMs_ = 0; int lastStage_ = -1;
  uint64_t nextToolMs_ = 0, nextSwordMs_ = 0;
  uint64_t axeSwapBackMs_ = 0; int axePrevSlot_ = -1;
  uint64_t shieldUntilMs_ = 0; bool shieldHeld_ = false;
  uint64_t nextLavaMs_ = 0, nextWaterMs_ = 0;
  int waterPrevSlot_ = -1; uint64_t waterRestoreMs_ = 0;
  uint64_t lastAttackSeen_ = 0;
  int prevToolSlot_ = -1;

  static const char* toolFor(const std::string& bn) {
    if (contains(bn, "stone") || contains(bn, "ore") || contains(bn, "deepslate") ||
        contains(bn, "granite") || contains(bn, "diorite") || contains(bn, "andesite") ||
        contains(bn, "obsidian") || contains(bn, "netherrack") || contains(bn, "cobble") ||
        contains(bn, "brick") || contains(bn, "quartz") || contains(bn, "amethyst") ||
        contains(bn, "calcite") || contains(bn, "tuff") || contains(bn, "blackstone") ||
        contains(bn, "basalt") || contains(bn, "concrete") || contains(bn, "ice")) return "pickaxe";
    if (contains(bn, "dirt") || contains(bn, "grass_block") || contains(bn, "sand") ||
        contains(bn, "gravel") || contains(bn, "clay") || contains(bn, "snow") ||
        contains(bn, "soul_") || contains(bn, "mud") || contains(bn, "farmland") ||
        contains(bn, "podzol") || contains(bn, "moss")) return "shovel";
    if (contains(bn, "log") || contains(bn, "planks") || contains(bn, "wood") ||
        contains(bn, "bamboo") || contains(bn, "fence") || contains(bn, "door") ||
        contains(bn, "chest") || contains(bn, "bookshelf") || contains(bn, "crafting")) return "axe";
    if (contains(bn, "hay") || contains(bn, "leaves") || contains(bn, "sculk") ||
        contains(bn, "sponge") || contains(bn, "target") || contains(bn, "nether_wart")) return "hoe";
    return nullptr;
  }
  static int tier(const std::string& item) {
    if (contains(item, "netherite")) return 6;
    if (contains(item, "diamond")) return 5;
    if (contains(item, "golden")) return 4;
    if (contains(item, "iron")) return 3;
    if (contains(item, "stone")) return 2;
    if (contains(item, "wooden")) return 1;
    return 0;
  }
  static int bestHotbar(const PlayerInfo& p, const char* needle) {
    int best = -1, bestTier = -1;
    for (int i = 0; i < 9; i++) {
      if (p.hotbar[i].empty || !contains(p.hotbar[i].itemName, needle)) continue;
      int t = tier(p.hotbar[i].itemName);
      if (t > bestTier) { bestTier = t; best = i; }
    }
    return best;
  }
  static int maxDur(const std::string& item) {
    if (contains(item, "netherite")) return 2000;
    if (contains(item, "diamond")) return 1500;
    if (contains(item, "iron")) return 250;
    if (contains(item, "stone")) return 130;
    if (contains(item, "wooden")) return 60;
    if (contains(item, "golden")) return 32;
    return 200;
  }
  // the reference AutoTool: argmax over the hotbar of tool speed (tier + enchant proxy),
  // skipping nearly-broken tools (maxDamage - damage <= 10).
  static int bestTool(const PlayerInfo& p, const char* needle) {
    int best = -1, bestScore = -1;
    for (int i = 0; i < 9; i++) {
      const ItemStackInfo& it = p.hotbar[i];
      if (it.empty || !contains(it.itemName, needle)) continue;
      if (maxDur(it.itemName) - (int)it.damage <= 10) continue; // the reference durability gate
      int score = tier(it.itemName) * 10 + (it.enchanted ? 5 : 0); // efficiency proxy
      if (score > bestScore) { bestScore = score; best = i; }
    }
    return best;
  }

  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) {
      if (shieldHeld_) { game.setKey(keys::K_MOUSE_RIGHT, false); shieldHeld_ = false; }
      return;
    }
    if (!snap.inGame) return;
    uint64_t now = nowMs();

    // ---- auto tool (the reference AutoTool): swap to the best tool while the attack key is
    // held, remember the previous slot and restore it once we stop mining
    bool toolOn = m.bval("auto-item-auto-tool") && !snap.onScreen &&
                  (!m.bval("auto-item-require-sneak") || snap.self.sneaking);
    if (toolOn) {
      int stage = game.destroyStage();
      bool mining = client().mouseDown(0) || stage >= 0;
      Vec3 look = mcLookDir(snap.self.yaw, snap.self.pitch);
      std::string bn = game.blockNameAt(snap.self.eye + look * 4.f);
      const char* needle = (mining && !bn.empty()) ? toolFor(bn) : nullptr;
      int best = needle ? bestTool(snap.self, needle) : -1;
      if (best >= 0 && best != snap.self.hotbarIndex) {
        if (lastStage_ < 0) mineSinceMs_ = now;
        if (now - mineSinceMs_ >= (uint64_t)(m.fval("auto-item-delay") * 50.f) && now >= nextToolMs_) {
          // shared hotbar manager: it remembers the pre-mining slot for release()
          if (invq::hold(game, snap.self, best, 3600000)) {
            prevToolSlot_ = best; // flag: tool held until we stop mining
            nextToolMs_ = now + 600;
          }
        }
      } else if (!mining && prevToolSlot_ >= 0) {
        invq::release(game, snap.self);
        prevToolSlot_ = -1; // the reference: restore the slot we had before mining
      }
      lastStage_ = stage;
    } else {
      lastStage_ = -1;
      if (prevToolSlot_ >= 0) {
        invq::release(game, snap.self);
        prevToolSlot_ = -1;
      }
    }

    // ---- auto sword: best sword in hand while attacking an enemy
    if (m.bval("auto-item-auto-sword") && !snap.onScreen) {
      if (client().mouseDown(0) && now >= nextSwordMs_ &&
          !contains(snap.self.heldName, "sword")) {
        const EntityInfo* t = bestTarget(snap, "Players", reachLimit() + 0.5f, 45.f, true);
        if (t) {
          int best = bestHotbar(snap.self, "sword");
          // a lasting switch (no swap-back): the sword becomes the resting slot
          if (best >= 0 && invq::hold(game, snap.self, best)) { invq::keep(); nextSwordMs_ = now + 800; }
        }
      }
    }

    // ---- auto axe: switch to the axe while an enemy is in our face (shield-breaker stance)
    if (m.bval("auto-item-auto-axe") && !snap.onScreen) {
      const EntityInfo* t = bestTarget(snap, "Players", 3.2f, 180.f, true);
      bool engaged = false;
      if (t) { // are they looking at us?
        Vec3 toUs = (snap.self.pos - t->pos).normalized();
        Vec3 theirLook = mcLookDir(t->yaw, t->pitch);
        engaged = toUs.dot(theirLook) > 0.6f;
      }
      if (engaged && (axePrevSlot_ >= 0 || contains(snap.self.heldName, "sword"))) {
        // re-asserted every frame while engaged: the axe stays out for the whole stance
        int axe = bestHotbar(snap.self, "axe");
        if (axe >= 0 && invq::hold(game, snap.self, axe, 3600000)) { axePrevSlot_ = axe; axeSwapBackMs_ = now + 700; }
      } else if (axePrevSlot_ >= 0 && now >= axeSwapBackMs_) {
        invq::release(game, snap.self);
        axePrevSlot_ = -1;
      }
    }

    // ---- auto shield: raise the shield right after our own attacks (0 = off)
    if (m.fval("auto-item-auto-shield") > 0.f) {
      if (combat().attackAtMs != lastAttackSeen_) {
        lastAttackSeen_ = combat().attackAtMs;
        shieldUntilMs_ = now + (uint64_t)m.fval("auto-item-auto-shield");
      }
      bool hasShield = contains(snap.self.offhand.itemName, "shield") || contains(snap.self.heldName, "shield");
      bool want = hasShield && now < shieldUntilMs_ && !snap.onScreen;
      if (want != shieldHeld_) { game.setKey(keys::K_MOUSE_RIGHT, want); shieldHeld_ = want; }
    }

    // ---- auto lava: pour lava under a nearby enemy while holding a lava bucket
    if (m.bval("auto-item-auto-lava") && !snap.onScreen &&
        contains(snap.self.heldName, "lava_bucket") && now >= nextLavaMs_) {
      const EntityInfo* t = bestTarget(snap, "Players", 3.5f, 180.f, true);
      if (t && game.blockNameAt(t->pos) != "lava") {
        Vec3 below(std::floor(t->pos.x), std::floor(t->pos.y - 1.f), std::floor(t->pos.z));
        game.useItemOn(Vec3(t->pos.x, t->pos.y, t->pos.z), below, 1 /*UP*/);
        nextLavaMs_ = now + 2500;
      }
    }

    // ---- auto water: put water below us while burning
    if (m.bval("auto-item-auto-water") && !snap.onScreen && snap.self.burning && now >= nextWaterMs_) {
      int wslot = findHotbar(snap.self, "water_bucket");
      if (wslot >= 0) {
        if (waterPrevSlot_ < 0) {
          if (invq::hold(game, snap.self, wslot, 3600000)) { // retries while the switch window is busy
            waterPrevSlot_ = wslot; // flag: bucket held until the fire is out
            waterRestoreMs_ = now + 250;
          }
        } else if (now >= waterRestoreMs_) {
          Vec3 below(std::floor(snap.self.pos.x), std::floor(snap.self.pos.y - 1.f), std::floor(snap.self.pos.z));
          game.useItemOn(Vec3(snap.self.pos.x, snap.self.pos.y, snap.self.pos.z), below, 1 /*UP*/);
          nextWaterMs_ = now + (uint64_t)((11.f - m.fval("auto-item-water-speed")) * 100.f);
        }
      }
    } else if (waterPrevSlot_ >= 0 && now >= waterRestoreMs_ + 100) {
      invq::release(game, snap.self);
      waterPrevSlot_ = -1;
    }
  }
  void onDisable(Module&) override {
    if (Game* g = client().game()) {
      if (shieldHeld_) g->setKey(keys::K_MOUSE_RIGHT, false);
      // one shared hold: a single release restores the pre-swap slot
      if (waterPrevSlot_ >= 0 || axePrevSlot_ >= 0 || prevToolSlot_ >= 0) invq::release(*g, client().snap().self);
    }
    shieldHeld_ = false; waterPrevSlot_ = -1; axePrevSlot_ = -1; prevToolSlot_ = -1;
  }
};
REGISTER_BEHAVIOR(AutoItemB, "auto-item");
} // namespace

// ================================================================ Right Clicker
namespace {
struct RightClickerB : Behavior {
  bool holding_ = false;
  uint64_t nextMs_ = 0;
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { holding_ = false; return; }
    if (!snap.inGame || client().gameplayPaused()) { holding_ = false; return; }
    bool invOk = !snap.onScreen || (m.bval("right-clicker-inventory") && client().keyDown(keys::K_LEFT_SHIFT));
    if (!invOk) { holding_ = false; return; }
    if (m.bval("right-clicker-ignore-left-click") && client().mouseDown(0)) { holding_ = false; return; }
    const ItemStackInfo& held = snap.self.hotbar[snap.self.hotbarIndex];
    if (m.bval("right-clicker-blocks-only") && !snap.self.holdingBlock) { holding_ = false; return; }
    if (m.bval("right-clicker-wool-only") && (!snap.self.holdingBlock || !contains(held.itemName, "wool"))) { holding_ = false; return; }
    if (m.bval("right-clicker-projectiles") && !snap.self.holdingProjectile) { holding_ = false; return; }

    if (!client().mouseDown(1)) { holding_ = false; return; } // only while the user holds right click
    uint64_t now = nowMs();
    if (!holding_) {
      holding_ = true;
      nextMs_ = now + (uint64_t)m.fval("right-clicker-start-delay");
      return;
    }
    if (now < nextMs_) return;
    game.useItem();
    // the reference: the click interval is re-sampled from a random CPS on every click
    double cps = rng().range(12.0, 16.0);
    nextMs_ = now + (uint64_t)(1000.0 / cps);
  }
};
REGISTER_BEHAVIOR(RightClickerB, "right-clicker");
} // namespace

// ================================================================ Fast Break
namespace {
struct FastBreakB : Behavior {
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) return;
    if (!snap.inGame) return;
    if (m.bval("fast-break-tools-only") && !holdingTool(snap)) return;
    int stage = game.destroyStage();
    if (stage < 0) return;

    if (m.bval("fast-break-ignore-beds")) {
      Vec3 look = mcLookDir(snap.self.yaw, snap.self.pitch);
      std::string bn = game.blockNameAt(snap.self.eye + look * 4.5f);
      for (auto& b : kBedBlocks) if (bn == b) return;
    }
    if (m.bval("fast-break-instant")) { game.finishDestroy(); return; }
    float mult = std::max(1.f, m.fval("fast-break-multiplier"));
    if (stage >= (int)(10.f / mult)) game.finishDestroy(); // 10 = vanilla complete
  }
};
REGISTER_BEHAVIOR(FastBreakB, "fast-break");
} // namespace

// ================================================================ Refill
namespace {
struct RefillB : Behavior {
  KeyEdge key_;
  bool active_ = false;
  uint64_t nextMs_ = 0;
  bool isSoup(const ItemStackInfo& s) { return !s.empty && (contains(s.itemName, "stew") || contains(s.itemName, "soup")); }
  bool isPotion(const ItemStackInfo& s) { return !s.empty && contains(s.itemName, "potion"); }
  bool wantItem(const Module& m, const ItemStackInfo& s) {
    std::string items = m.enumVal("refill-items");
    if (items == "Potions") return isPotion(s);
    if (items == "Soups") return isSoup(s);
    return isSoup(s) || isPotion(s);
  }
  static int stackMax(const std::string& item) {
    if (contains(item, "stew") || contains(item, "soup") || contains(item, "potion") ||
        contains(item, "bucket") || contains(item, "sword") || contains(item, "pickaxe") ||
        contains(item, "axe") || contains(item, "shovel") || contains(item, "hoe")) return 1;
    return 64;
  }
  // the reference: fixed delay between refills, re-randomized per move (+/-30% of the window)
  uint64_t rollDelay(const Module& m) {
    float base = 125.f - m.fval("refill-speed") * 12.5f;
    double d = base + rng().range(-base * 0.3, base * 0.3);
    return (uint64_t)std::max(0.0, d);
  }
  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { active_ = false; return; }
    if (!snap.inGame || snap.onScreen || client().gameplayPaused()) { active_ = false; return; }

    bool want = false;
    if (m.kval("refill-refill-key")) want = key_.pressed(m.kval("refill-refill-key"));
    if (!want && m.bval("refill-auto-refill")) {
      int hotCount = 0;
      for (int i = 0; i < 9; i++) if (wantItem(m, snap.self.hotbar[i])) hotCount++;
      want = hotCount < 2;
    }
    if (want) active_ = true;
    if (!active_) return;

    uint64_t now = nowMs();
    if (now < nextMs_) return;

    // 1) clear empty bowls out of the hotbar
    if (m.bval("refill-clear-hotbar")) {
      for (int i = 0; i < 9; i++) {
        const ItemStackInfo& h = snap.self.hotbar[i];
        if (!h.empty && contains(h.itemName, "bowl")) {
          game.clickSlot(36 + i, 0, "QUICK_MOVE"); // hotbar -> main inventory
          nextMs_ = now + rollDelay(m);
          return;
        }
      }
    }
    // 2) the reference: top up partial stacks -- 3x PICKUP: pick source, place on hotbar, return the rest
    for (int i = 0; i < 9; i++) {
      const ItemStackInfo& h = snap.self.hotbar[i];
      if (h.empty || !wantItem(m, h) || stackMax(h.itemName) <= 1) continue;
      if (h.count >= stackMax(h.itemName)) continue; // already full
      for (int j = 0; j < 27; j++) {
        const ItemStackInfo& src = snap.self.mainInv[j];
        if (src.empty || src.itemName != h.itemName) continue;
        int srcSlot = 9 + j, dstSlot = 36 + i;
        game.clickSlot(srcSlot, 0, "PICKUP");
        game.clickSlot(dstSlot, 0, "PICKUP");
        game.clickSlot(srcSlot, 0, "PICKUP");
        nextMs_ = now + rollDelay(m);
        return;
      }
    }
    // 3) move matching stacks into empty hotbar slots
    if (emptyHotbarSlot(snap.self) >= 0) {
      for (int j = 0; j < 27; j++) {
        if (!wantItem(m, snap.self.mainInv[j])) continue;
        game.clickSlot(9 + j, 0, "QUICK_MOVE"); // main -> hotbar (first empty slot)
        nextMs_ = now + rollDelay(m);
        return;
      }
    }
    active_ = false; // nothing left to move
  }
};
REGISTER_BEHAVIOR(RefillB, "refill");
} // namespace

// ================================================================ Auto Totem
namespace {
struct AutoTotemB : Behavior {
  int step_ = 0;      // 0 = idle, 1 = totem moved to hotbar, waiting for the offhand swap
  int h_ = -1;        // scratch hotbar slot used for the two swaps
  uint64_t nextMs_ = 0, lastSwapMs_ = 0;
  bool swapped_ = false; // we put a totem on (switch-back knows the slot)
  float backThresh_ = -1.f;

  // the reference: swap delays are randomized per cycle around the configured base,
  // inside the [Delay min, Delay max] window
  uint64_t rollDelay(const Module& m) {
    float d = m.fval("auto-totem-delay");
    float wmin = m.fval("auto-totem-delay-min"), wmax = m.fval("auto-totem-delay-max");
    double jitter = rng().range((double)std::min(wmin, wmax), (double)std::max(wmin, wmax));
    return (uint64_t)std::max(0.f, d + (float)jitter);
  }

  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) { step_ = 0; backThresh_ = -1.f; return; }
    if (!snap.inGame || snap.onScreen) return;
    if (clickq::pending()) return; // our last swap is still queued (reference PacketQueue)
    // wait while shielding: don't rip the totem out mid-block
    if (m.bval("auto-totem-wait-when-shielding") && snap.self.usingItem) return;
    uint64_t now = nowMs();
    uint64_t delay = rollDelay(m);
    // Health: below the threshold every heartbeat counts -- skip the wait entirely
    bool urgent = snap.self.health + snap.self.absorption <= m.fval("auto-totem-health");
    if (urgent) delay = 0;
    bool offHasTotem = contains(snap.self.offhand.itemName, "totem");

    if (offHasTotem) {
      if (m.bval("auto-totem-switch-back") && swapped_) {
        // the reference: the switch-back health threshold is re-randomized every cycle
        if (backThresh_ < 0.f)
          backThresh_ = snap.self.maxHealth * (float)rng().range(0.75, 0.95);
        if (snap.self.health >= backThresh_ && now - lastSwapMs_ >= delay) {
          clickq::submit(game, snap, 45, h_, "SWAP"); // old item back to the offhand, totem to hotbar h_
          swapped_ = false;
          backThresh_ = -1.f;
        }
      }
      return;
    }
    if (now < nextMs_) return;

    // totem already in the hotbar -> single swap straight to the offhand
    for (int i = 0; i < 9; i++) {
      if (!snap.self.hotbar[i].empty && contains(snap.self.hotbar[i].itemName, "totem")) {
        clickq::submit(game, snap, 45, i, "SWAP");
        lastSwapMs_ = now;
        nextMs_ = now + delay;
        swapped_ = true;
        h_ = i;
        return;
      }
    }
    // totem in the main inventory -> two swaps through a hotbar slot
    if (step_ == 0) {
      for (int j = 0; j < 27; j++) {
        if (snap.self.mainInv[j].empty || !contains(snap.self.mainInv[j].itemName, "totem")) continue;
        h_ = emptyHotbarSlot(snap.self);
        if (h_ < 0) h_ = snap.self.hotbarIndex; // sacrifice the held slot
        clickq::submit(game, snap, 9 + j, h_, "SWAP"); // totem -> hotbar h_
        step_ = 1;
        nextMs_ = now + delay;
        return;
      }
    } else {
      clickq::submit(game, snap, 45, h_, "SWAP"); // offhand <-> hotbar h_ (totem lands in the offhand)
      step_ = 0;
      swapped_ = true;
      lastSwapMs_ = now;
      nextMs_ = now + delay;
    }
  }
  void onDisable(Module&) override { step_ = 0; if (Game* g = client().game()) clickq::clear(*g); }
};
REGISTER_BEHAVIOR(AutoTotemB, "auto-totem");
} // namespace

} // namespace grinch::bh
