// GRINCH cross-module managers: the coordination layer the reference client had as
// TargetManager / TargetTracker / RotationManager / AimManager. Behaviors keep
// their own logic; these make them agree on WHO to fight, WHO turns the camera,
// WHO may attack this tick and WHO owns the hotbar, so combinations of modules
// work together instead of fighting.
//
// Same threading model as helpers.h: everything runs on the render/game thread
// (Client::frame) only.
#pragma once
#include "modules/helpers.h"

namespace grinch::bh {

// ================================================================ TargetManager
// Reference TargetManager + TargetTracker combined:
//  - modules register the entity they are currently fighting (aim assist locks a
//    target -> registerTarget). Everyone else asks primary() and gets the same
//    entity: strafe orbits it, velocity checks it, visuals highlight it.
//  - the attacker tracker answers "who last hurt us / who placed that crystal"
//    (reference: 15 blocks, 5s expiry) for velocity's require-target, strafe's
//    combo mode and auto-shield's tracker.
namespace tgt {
// per-frame housekeeping (drop dead / stale registrations, expire attacker)
void beginFrame(const GameSnapshot& s);

// a module is engaging this entity right now (fresh weight: later calls win)
void registerTarget(uint64_t handle);

// the consensus combat target: freshest registered engagement (our own last
// attack counts too), falling back to the tracked attacker. Null when nobody
// is fighting anything valid right now.
const EntityInfo* primary(const GameSnapshot& s);

// was our latest hit an explosion? (a crystal / TNT near us vanished that frame)
bool hurtByExplosion();

// we took a fresh hit: infer + remember the attacker (nearest non-friend player
// in knockback range; reference tracks the damage-source entity).
void onSelfHurt(const GameSnapshot& s);

// the tracked attacker, or null when older than maxAgeMs / dead / too far.
const EntityInfo* attacker(const GameSnapshot& s, uint64_t maxAgeMs = 5000);

// shared query for visuals: primary target or fresh attacker.
bool isTarget(const GameSnapshot& s, uint64_t handle);
} // namespace tgt

// ================================================================ Totem pops
// Reference "PingManager" (it counts EntityStatus 35 = totem pop per player,
// cleared on death / world change). The status packet isn't visible here, so a
// pop is read from its effect: a player at ~1 HP suddenly holding Absorption II
// (totem: health -> 1, Absorption II, Regeneration II).
namespace pops {
void track(const GameSnapshot& s);  // per frame (Client::frame, before behaviors)
int count(uint64_t handle);         // pops since that player last died
} // namespace pops

// ================================================================ Click queue
// Reference PacketQueue + its KeyboardInput hook: inventory clicks go out only
// while the server sees us neither sprinting nor moving. A click made mid-run
// waits; meanwhile the movement input is held at zero for a tick (sprint drops),
// then the whole batch is sent in order and sprint is restored if forward is
// still held. Nothing safe within 5 ticks -> the batch is dropped.
namespace clickq {
void submit(Game& g, const GameSnapshot& s, int slot, int button, const char* type);
bool pending();                         // owners skip re-deciding while true
void clear(Game& g);                    // drop the batch (owner disabled)
void tick(Game& g, const GameSnapshot& s); // per game tick (Client::frame tick pass)
} // namespace clickq

// ================================================================ RotationManager
// Reference RotationManager: ONE writer of the player rotation. Modules submit a
// desired rotation each frame; the highest-priority submission (last one wins
// ties, like the reference's last-writer) is applied with exponential
// smoothing. The reference smoothed 0.4 per game tick and restored the real
// rotation after the movement packet (silent aim); here the snapshot pipeline
// cannot interleave with the player update, and single-player needs no packet
// trick, so the winning rotation is simply turned to smoothly (same curve).
namespace rot {
enum class Prio : uint8_t { Camera = 0, Combat = 1, Critical = 2 };

// submit a desired rotation for this frame. speed = module smoothing
// (higher = snappier; aim-assist speed style), pitchSpeed = the vertical
// smoothing when it differs (0 = same as speed). Applied at frame end.
void look(float yaw, float pitch, Prio prio, float speed = 6.f, float pitchSpeed = 0.f);
// Anchor the look just submitted to an entity: the aim point is that entity's
// position + `offset` (and yawJitter degrees). Agent-backed games then work the
// angles out game-side every frame from LIVE positions -- a 20 Hz snapshot
// made the aim chase a stale point and fight the player's mouse.
void anchor(uint64_t entity, const Vec3& offset, float yawJitter = 0.f);

// submit the module's OWN already-smoothed rotation (it ran its own curve, like
// the ported smoothAngle sites): the manager only arbitrates and writes it
// as-is at frame end.
void write(float yaw, float pitch, Prio prio);

// write a rotation NOW, bypassing smoothing (utility snap-rotate /
// snap-act-restore patterns). Still the single writer.
void snap(float yaw, float pitch);

// frame-end apply: turn the winning submission into the one setRotation call.
void apply(Game& g, const GameSnapshot& s);
} // namespace rot

// ================================================================ AimManager
// Reference AimManager: the shared attack authority. One attack per gate
// window so two modules never swing in the same tick, plus a humanized
// reaction pause before the first click after acquiring a target.
namespace atk {
// may a module attack right now? (minGapMs since the last shared attack;
// also true when no attack has happened yet). The module that made the last
// attack may chain another in the same tick (its own combo); other modules
// wait out the gap. Click-driven modules pass one tick (50) so they never
// swing in the same tick as another module but keep their own CPS.
bool mayAttack(uint64_t minGapMs = 120);

// registerAttack() reports here so the gate knows which module swung.
void noteAttack();

// one shield break per raised shield: the first shield-breaking module to act on
// a target claims it, the others leave that target alone until the claim lapses.
void claimShield(uint64_t handle, uint64_t forMs = 800);
bool shieldClaimed(uint64_t handle);

// Every shield check: a raised shield that stops hits. Some servers (stun plugins) drop the
// shield sound, and a custom shield can let melee through with no sound either. No check here
// listens for the sound. A silent shield still counts; one that took a melee hit from the
// front and let the damage through stops counting until that player lowers it.
bool shieldUp(const EntityInfo& e);
void trackShields(const GameSnapshot& s); // once per frame

// Shield Breaker 3 is on with an axe in the hotbar: hits on a raised shield go through.
bool shieldBreakerArmed(const GameSnapshot& s);
// A module's main hit on `handle` (Triggerbot, Auto Clicker): Shield Breaker 3 turns it
// into the shield break when it applies, else a plain attack. Registers the hit.
// false = nothing sent, try again next tick.
bool moduleHit(Game& g, const GameSnapshot& s, uint64_t handle);

// humanized reaction gate for `acquiredMs` (a target-acquisition timestamp):
// true once a per-acquisition random delay (reference: 5-15ms + 35-55ms) has
// passed. The delay is drawn once per acquisition stamp.
bool reactionElapsed(uint64_t acquiredMs);
} // namespace atk

// ================================================================ InvManager
// Reference-style inventory switching discipline: modules do not fight over the
// hotbar. hold() remembers the original slot once, rate-limits actual switches
// (first requester wins a short window; later holds just extend it), and
// auto-reverts to the original slot after the hold lapses or release() is
// called -- the swap-revert bookkeeping every module used to own for itself.
namespace invq {
// request holding `slot`. Returns true when the held slot IS `slot` (switch
// landed / already there) -- modules run their action only then. revertMs
// after the last hold() the original slot is restored automatically. owner
// tags the requesting module: an atomic same-module sequence (swap -> use ->
// swap, the reference's silent-swap chains) always runs, while DIFFERENT
// modules take turns (one real switch per short window). The module being
// dispatched (setActiveModule) takes precedence over `owner`: a stack-local
// Swapper's address is not unique across modules' tick() frames.
bool hold(Game& g, const PlayerInfo& p, int slot, uint64_t revertMs = 600, const void* owner = nullptr);

// Client::frame tags the module whose behavior is about to run (null after the
// pass), so hold() and atk::mayAttack() can tell same-module sequences from
// cross-module contention.
void setActiveModule(const void* module);

// restore the original slot immediately and forget the hold.
void release(Game& g, const PlayerInfo& p);

// the module chose to STAY on the switched slot (its swap-back setting is off):
// forget the hold without restoring, so housekeep doesn't revert it later. The
// switched slot becomes the player's resting slot -- there is one shared hold,
// so this also ends any other module's pending revert.
void keep();

// per-frame housekeeping (auto-revert lapsed holds) -- called by Client::frame.
void housekeep(Game& g, const GameSnapshot& s);

// the slot the player was really on before any module switched (for callers
// that need to put an item back somewhere specific).
int originalSlot();
int wantedSlot(); // the slot the current hold is for (-1 = no hold)
} // namespace invq

// Toast notifications (bottom-right). The client draws them every frame so a
// bind press is visible with the HUD module off (modules/visual.cpp).
void drawNotifications(const GameSnapshot& snap, DrawList& dl, float scale);

} // namespace grinch::bh
