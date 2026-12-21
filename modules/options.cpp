// GRINCH options-category behaviors (3 modules): friends, options, teams.
#include "modules/helpers.h"

namespace grinch::bh {
using namespace grinch;

#define REGISTER_BEHAVIOR(cls, id) \
  static const bool s_reg_##cls = \
    grinch::Behavior::registerBehavior(id, [] { return std::unique_ptr<grinch::Behavior>(new cls()); })

// ================================================================ Friends
// Middle-click friend management; friend_ flags/colors for the other modules
// are filled per frame from the shared FriendList (snapshot + helpers).
namespace {
struct FriendsB : Behavior {
  void onMouseButton(Module& m, int button, bool down, const GameSnapshot& snap) override {
    if (!down || button != 2) return; // middle click toggles friends
    if (!m.enabled.load() || !m.bval("friends-middle-click-friends")) return;
    if (!snap.inGame || snap.onScreen || client().gameplayPaused()) return;
    Game* g = client().game();
    if (!g) return;
    uint64_t t = g->crosshairEntity();
    if (!t) return;
    const EntityInfo* e = byHandle(snap, t);
    if (!e || e->kind != EntKind::Player || e->name.empty()) return;
    if (friends.isFriend(e->name)) {
      friends.remove(e->name);
      client().notify("Removed friend: " + e->name, theme::RED);
    } else {
      friends.add(e->name);
      client().notify("Added friend: " + e->name, theme::GREEN);
    }
    friends.save();
  }
};
REGISTER_BEHAVIOR(FriendsB, "friends");
} // namespace

// ================================================================ Options
// Global game-tweaks: no-hit-delay (attack speed), no-jump-delay, no-use-delay,
// fullbright (gamma), graphics quality and weapon preferences.
namespace {
struct OptionsB : Behavior {
  bool gammaOn_ = false;        // did WE raise gamma?
  int graphicsFast_ = -1;       // last graphics mode we applied (-1 = none)
  uint64_t nextGammaMs_ = 0;   // fullbright re-assert throttle

  void onEnable(Module&) override {
    // re-derive what we own so frame() applies fresh
    gammaOn_ = false;
    graphicsFast_ = -1;
  }

  void onDisable(Module&) override {
    Game* g = client().game();
    if (!g) return;
    g->setAttackSpeed(4.f); // vanilla player attack-speed base
    if (gammaOn_) g->setGamma(1.f);
    if (graphicsFast_ == 1) g->setGraphicsFast(false); // restore Fancy (vanilla default)
    gammaOn_ = false;
    graphicsFast_ = -1;
  }

  void tick(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!snap.inGame) return;
    // no-hit-delay: 1.8-style attack rate (vanilla base is 4.0). Re-applied each
    // tick so respawn / world changes can't silently revert it.
    game.setAttackSpeed(m.bval("options-no-hit-delay") ? 16.f : 4.f);
    // no-use-delay: the right-click cooldown the game sets after using an item.
    if (m.bval("options-no-use-delay")) game.setRightClickDelay(0);
    // no-jump-delay: vanilla holds ~10 ticks between jumps while space is held.
    if (m.bval("options-no-jump-delay")) game.setNoJumpDelay(0);
  }

  void frame(Module& m, Game& game, const GameSnapshot& snap) override {
    if (!m.enabled.load()) return;
    // fullbright: raise gamma while on, restore vanilla brightness when off.
    // Applied on the transition and re-asserted every 2s -- a dropped RPC
    // (engine restart, agent reconnect) self-heals instead of leaving the
    // world dark until the toggle flips again.
    bool fb = m.bval("options-fullbright");
    if (snap.inGame && (fb != gammaOn_ || nowMs() >= nextGammaMs_)) {
      game.setGamma(fb ? 15.f : 1.f);
      gammaOn_ = fb;
      nextGammaMs_ = nowMs() + 2000;
    }
    // graphics: apply on change only (it recompiles chunks, keep it rare)
    bool fast = m.enumVal("options-graphics") == "Fast";
    if ((int)fast != graphicsFast_ && snap.inGame) {
      game.setGraphicsFast(fast);
      graphicsFast_ = fast ? 1 : 0;
    }
  }
};
REGISTER_BEHAVIOR(OptionsB, "options");
} // namespace

// ================================================================ Teams
// Passive module: teammate marks are filled per frame by the snapshot (server
// scoreboard team) and the settings are consulted live by helpers::isEnemyOf
// (Server/Color detection, ignore-for-visuals) and helpers::entityColor
// (teams-team-color). Registered so the module has a real behavior object.
namespace {
struct TeamsB : Behavior {};
REGISTER_BEHAVIOR(TeamsB, "teams");
} // namespace

} // namespace grinch::bh
