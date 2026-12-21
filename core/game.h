// Shared game snapshot and action interface for the native client and external Java agent.
#pragma once
#include "core/math.h"
#include "core/util.h"
#include "core/activity_data.h"
#include <vector>
#include <string>
#include <functional>
#include <unordered_map>
#include <mutex>
#include <atomic>

namespace grinch {

struct BlockScanSection { activity::Chunk chunk; int y = 0; };
using BlockScanTargets = std::unordered_map<std::string, uint32_t>;

enum class EntKind : uint8_t {
  Self = 0, Player, Hostile, Passive, Item, Fireball, Crystal, Projectile, Other
};

// Worn and held gear (Heart Indicators Math): the armor's item ids and the enchants that
// change damage, summed over armor or read off the held item, plus the effects on a hit.
struct GearInfo {
  std::string armor[4];   // head, chest, legs, feet
  int protection = 0, fireProt = 0, featherFall = 0, projProt = 0, blastProt = 0;
  int sharpness = 0, power = 0, density = 0, breach = 0;
  int strength = 0, weakness = 0; // effect level (amplifier + 1), 0 = none
};

struct EntityInfo {
  uint64_t handle = 0;     // internal: JNI global ref; external: entity id
  EntKind kind = EntKind::Other;
  std::string name;        // display name (player name / type name / item name)
  std::string typeName;    // registry name e.g. "minecraft:zombie"
  Vec3 pos, prevPos;
  Vec2 size{0.6f, 1.8f};   // width, height
  float yaw = 0, pitch = 0;
  float health = 20, maxHealth = 20, armor = 0, absorption = 0;
  int hurtTime = 0;
  bool invisible = false, glowing = false, onGround = true, dead = false, sprinting = false, sneaking = false;
  bool usingItem = false;    // actively using an item (shield block / eating)
  bool blocking = false;     // LivingEntity.isBlocking: a shield up and past its raise delay (modules: atk::shieldUp)
  bool friend_ = false, teammate = false, bot = false;
  uint32_t teamColor = 0xFFFFFFFF;
  int stackCount = 1;      // item entities
  int glowTime = 0;
  int id = 0;              // entity network id
  float distance = 0;      // distance to camera (filled by snapshot builder)
  int ageTicks = 0;        // Entity.tickCount: ticks since it spawned on our client
  uint64_t uuidHigh = 0, uuidLow = 0; // activity surveys: stable received entity identity
  bool baby = false, ownedPet = false, animal = false;
  // players only (anti-bot / ping-aware modules; reference AntiBot + TargetManager)
  int uuidVersion = -1;    // 4 = a real Mojang account; 0 = the nil UUID; -1 unknown
  bool inTab = false;      // has a tab-list (PlayerInfo) entry
  int tabLatency = -1;     // that entry's ping in ms (-1 = not in tab)
  int tabGameMode = -1;    // GameType id: 0 survival, 1 creative, 2 adventure, 3 spectator
  // explosion damage inputs (reference DamageUtil): armor toughness attribute,
  // Resistance level (amplifier + 1, 0 = none), protection EPF vs explosions
  // (sum over armor of Protection + 2 x Blast Protection, uncapped)
  float toughness = 0;
  int resistance = 0;
  int blastEpf = 0;
  std::string mainHand, offHand; // players: held item registry names (shield checks, nametags)
  GearInfo gear;           // players
  // the last damage event the client got for it (players): when, what kind, from whom. No amount.
  int64_t dmgStamp = 0;    // game time of it, changes on every event
  std::string dmgType;     // damage type id, "minecraft:on_fire"
  int dmgAttacker = 0, dmgDirect = 0; // entity ids, 0 = none
  bool dmgHasPos = false;
  Vec3 dmgPos;
};

struct ItemStackInfo {
  std::string itemName;    // registry path e.g. "minecraft:diamond_sword"
  std::string display;     // display name
  int count = 1;
  float damage = 0;        // durability damage
  bool enchanted = false;
  bool empty = true;
};

struct PlayerInfo {
  Vec3 pos, prevPos, eye, velocity;
  float yaw = 0, pitch = 0;
  float health = 20, maxHealth = 20, absorption = 0, armor = 0;
  int food = 20;
  bool onGround = true, sprinting = false, sneaking = false, usingItem = false, inWater = false, burning = false;
  int hurtTime = 0;
  int gameMode = 0;        // 0=survival 1=creative 2=adventure 3=spectator
  int hotbarIndex = 0;
  ItemStackInfo hotbar[9];
  ItemStackInfo mainInv[27];  // inventory list slots 9-35 (menu slot = 9+index)
  ItemStackInfo offhand; // armor pieces are not tracked per-slot (float armor above holds the total)
  bool holdingWeapon = false, holdingBlock = false, holdingProjectile = false;
  std::string heldName;
  uint32_t teamColor = 0xFFFFFFFF; // scoreboard team color (Teams "Color" mode)
  int ping = 0;                    // server latency (ms) from our own tab-list entry; 0 singleplayer/unknown
  float attackStrength = 1;        // Player.getAttackStrengthScale(0): 1 = fully charged
  float fallDistance = 0;          // blocks fallen this fall (crit timing)
  int id = 0;                      // our entity network id
  int ageTicks = 0;
  GearInfo gear;
  // explosion damage inputs (reference DamageUtil): armor toughness attribute,
  // Resistance level (amplifier + 1, 0 = none), protection EPF vs explosions
  // (sum over armor of Protection + 2 x Blast Protection, uncapped)
  float toughness = 0;
  int resistance = 0;
  int blastEpf = 0;
};

struct ChatLine {
  std::string text;
  uint64_t addedTime = 0;
};

struct GameSnapshot {
  PlayerInfo self;
  std::vector<EntityInfo> entities;   // everything except self
  std::vector<EntityInfo> items;      // ground items (also in entities)
  Vec3 cameraEye; float cameraYaw = 0, cameraPitch = 0, fovY = 70;
  int windowW = 1920, windowH = 1080;
  bool inGame = false;       // has level + player
  int difficulty = 2;        // world Difficulty id: 0 peaceful, 1 easy, 2 normal, 3 hard
  bool onScreen = false;    // a screen (chat/inventory) is open
  bool windowFocused = true;
  int fps = 0;
  float tickDelta = 0;       // partial tick
  std::string screenTitle;
  std::vector<std::string> playerNames; // players in the level's player list (anti-bot)
  std::vector<ChatLine> chat; // last N chat lines
  uint64_t time = 0;          // nowMs
  float serverMspt = 50;       // server ms per tick (for HUD/TPS)
  // inventory (main 36 slots when a container screen is open; hotbar 0-8 + main 9-35)
  std::vector<ItemStackInfo> containerSlots; // slots of the open container menu (or inventory menu)
  int openContainerId = -1;
  int openContainerSize = 0;
  CameraInfo camera() const {
    CameraInfo c;
    c.eye = cameraEye; c.yawDeg = cameraYaw; c.pitchDeg = cameraPitch; c.fovYDeg = fovY;
    c.aspect = (float)windowW / (float)std::max(1, windowH);
    c.screenW = windowW; c.screenH = windowH;
    return c;
  }
};

// Action layer -- implemented per mode.
class Game {
public:
  virtual ~Game() = default;

  // Input & combat
  // Every click here is the game's own (Minecraft.startAttack / startUseItem, what the mouse
  // button runs), so it swings, costs charge and gets refused exactly as a real one does.
  // A left click on this entity, wherever the crosshair is.
  virtual void attack(uint64_t entityHandle) = 0;
  // A left click at the crosshair: swings at air, starts mining a block. It never hits an
  // entity: that is attack(), once a module has decided who.
  virtual void leftClick() = 0;
  // attribute swap: hotbar slot in + attack leave together, in one go, so the server
  // handles both before its next tick. swapBack also restores the current slot.
  virtual void swapAttack(uint64_t entityHandle, int slot, bool swapBack) = 0;
  virtual void useItem() = 0;                     // right click (item use)
  // spear jab (1.21.11 piercing attack: what triggers Lunge). No-op without a spear.
  virtual void piercingAttack() {}
  virtual void useItemOn(Vec3 hit, Vec3 blockPos, int dir /*0-5: D,W,N,S,E,U? see impl*/) = 0;
  virtual void setRotation(float yaw, float pitch, bool instant = false) = 0;
  // Turn smoothly toward (yaw, pitch) at the rotation manager's exponential
  // rates, stepping from the game's LIVE rotation every frame; rateP < 0 leaves
  // the pitch alone. Agent-backed games do this game-side and return true: their
  // snapshot is up to a tick old, and stepping from it overwrote the player's own
  // mouse movement. In-process games return false and the manager steps itself.
  virtual bool aimToward(float yaw, float pitch, float rateY, float rateP) {
    (void)yaw; (void)pitch; (void)rateY; (void)rateP;
    return false;
  }
  // Like aimToward, but the aim point is entity(handle).position + offset and
  // the game works the angles out every frame from LIVE positions (agent-backed
  // games; true when handled). In-process games return false and the manager
  // steps toward the precomputed yaw/pitch, which is already fresh there.
  virtual bool aimAtEntity(uint64_t handle, const Vec3& offset, float yawJitter, float rateY, float rateP) {
    (void)handle; (void)offset; (void)yawJitter; (void)rateY; (void)rateP;
    return false;
  }
  // Silent rotation scope (reference RotationManager: aim the action, not the
  // camera). silentBegin saves the LIVE rotation the first time, then points the
  // player at (yaw, pitch); silentEnd puts that saved rotation back; silentCommit
  // keeps the new rotation as the real one (an intended camera move). Saving
  // game-side matters for agent modes: restoring the snapshot's yaw (up to a
  // tick old) yanked the camera back and ate the player's mouse movement.
  virtual void silentBegin(float yaw, float pitch) { setRotation(yaw, pitch, true); }
  virtual void silentEnd() {}
  virtual void silentCommit() {}
  virtual void setKey(int glfwKeyOrVk, bool down) = 0; // KeyMapping.setDown style
  virtual void jump() = 0; // one hop: see pressJump
  // A jump is one press: a key left down makes the game hop forever. Client::frame calls
  // updateJump, which lets go after long enough for a game tick (50 ms) to have seen it,
  // unless Space is physically held. A lagging tick may still miss it; that is one lost hop.
  void pressJump() { setKey(32 /*GLFW_KEY_SPACE*/, true); jumpPressed_ = true; jumpReleaseAtMs_ = 0; }
  void updateJump(uint64_t nowMs, bool spaceHeld) {
    if (!jumpPressed_) return;
    if (!jumpReleaseAtMs_) jumpReleaseAtMs_ = nowMs + 100;
    if (nowMs < jumpReleaseAtMs_) return;
    jumpPressed_ = false;
    setKey(32, spaceHeld);
  }
  virtual void setSprint(bool on) = 0;
  virtual void dropHeld(bool all) = 0;

  // Inventory
  virtual void clickSlot(int slotIdx, int button, const char* clickType) = 0;
  virtual void setHotbar(int idx) = 0;
  virtual void closeScreen() = 0;

  // World & misc
  virtual void setTimer(float rate) = 0;           // 1.0 = normal
  virtual void sendChat(const std::string& msg) = 0;
  virtual bool blockAt(const Vec3& pos) = 0;        // solid block check (collision-ish)
  virtual void holdFakeLag(bool on) = 0;            // pause server reads of our packets
  virtual void executeOnGameThread(std::function<void()> fn) = 0; // run on the render/game thread next frame

  // Feature actions (no-op defaults so every mode can link).
  virtual void scaleVelocity(float fx, float fy, float fz) {}  // Velocity: multiply current motion
  // Speeds are in tens of blocks per second. Returns true while the camera is active.
  virtual bool setFreecam(bool on, float speed = 0.f, float vertical = 0.f, bool freezeBody = true) { return false; }
  virtual void setReach(float blocks) {}                        // Reach: entity_interaction_range base
  virtual void setNametagsVisible(bool visible) {}             // Name Tags: hide vanilla tags
  virtual void setChatVisible(bool visible) {}                 // Chat: hide vanilla chat
  virtual void setRightClickDelay(int ticks) {}                // Fast Place: rightClickDelay field
  virtual void setNoJumpDelay(int ticks) {}                    // Options: no-jump-delay (noJumpDelay field)
  virtual void setGamma(float gamma) {}                         // Fullbright
  virtual void setGraphicsFast(bool fast) {}                    // Options: graphics Fancy/Fast
  virtual void setHideGui(bool hide) {}                         // (HUD option) hide the vanilla HUD
  virtual void setWeather(float rain, float thunder) {}         // rain/thunder strength 0-1 (0/0 = clear)
  virtual int destroyStage() { return -1; }                    // Fast Break: current break progress 0..10, -1 none

  // Combat / world queries used by the module behaviors (no-op defaults so every mode links).
  virtual uint64_t crosshairEntity() { return 0; }             // entity under the crosshair (0 = none)
  virtual int blockIndexAt(const Vec3& pos, const std::vector<std::string>& names) { return -2; }
  // ^ index of the block at pos within `names` (registry paths like "diamond_ore"), -1 = no match, -2 = unsupported
  virtual std::string blockNameAt(const Vec3& pos) { return {}; } // registry path of the block at pos ("" = air)
  virtual void blockScanSections(const Vec3& center, int range, std::vector<BlockScanSection>& out) { out.clear(); }
  virtual void scanBlockSection(BlockScanSection section, const BlockScanTargets& targets, std::vector<Vec3>& out) { out.clear(); }
  virtual bool blockScanBox(const Vec3& cell, const BlockScanTargets& targets, Box3& box, uint32_t& color) { return false; }
  virtual int anchorChargeAt(const Vec3& pos) { return -1; }  // respawn-anchor charges (0-4; -1 = unknown/air)
  virtual void setAttackSpeed(float speed) {}                  // Options: no-hit-delay (attack_speed base)
  virtual void finishDestroy() {}                             // Fast Break: instantly finish the block being mined

  // HUD queries
  virtual int pingMs() { return 0; }

  // Read-only activity-module capabilities. Unsupported adapters report zero;
  // they must not invent empty lighting data or force-load world chunks.
  virtual unsigned activityCapabilities() { return 0; }
  virtual uint64_t activityWorld() { return 0; }
  virtual activity::SectionRange primeSections() { return {}; }
  virtual bool loadedActivityChunks(std::vector<activity::Chunk>& out) { out.clear(); return false; }
  virtual bool readActivityChunk(activity::Chunk, activity::ChunkSample& out) { out = {}; return false; }
  virtual bool localMessage(const std::string&) { return false; } // local chat only, never server chat
  virtual void activityObserver(bool) {}
  virtual bool activityEvents(uint64_t&, std::vector<activity::Event>& out, bool& gap) { out.clear(); gap = false; return false; }

private:
  bool jumpPressed_ = false;
  uint64_t jumpReleaseAtMs_ = 0;
};

// Helper: is this entity a valid combat target for "players/entities/all"?
// Block / item ids come from Identifier.toShortString, which DROPS the default
// namespace ("respawn_anchor", not "minecraft:respawn_anchor"). Compare through
// this so both spellings match -- exact "minecraft:..." comparisons never did.
inline bool isId(const std::string& name, const char* path) {
  size_t n = std::char_traits<char>::length(path);
  if (name.size() == n) return name.compare(0, n, path) == 0;
  return name.size() == n + 10 && name.compare(0, 10, "minecraft:") == 0 && name.compare(10, n, path) == 0;
}

inline bool targetMatch(const EntityInfo& e, const std::string& mode) {
  if (mode == "Players") return e.kind == EntKind::Player;
  if (mode == "Crystals") return e.kind == EntKind::Crystal;
  if (mode == "Entities") return e.kind != EntKind::Player && e.kind != EntKind::Item;
  return e.kind == EntKind::Player || e.kind == EntKind::Hostile || e.kind == EntKind::Passive || e.kind == EntKind::Crystal;
}

// AWT key codes (GRINCH defaults) -> GLFW key codes used by the menu and behaviors.
// GRINCH's keybind defaults use java.awt.event.KeyEvent VK_ codes; we normalize:
//   letters/digits map to uppercase ASCII; others map to a small custom table.
inline int awtToUniversal(int awt) {
  if (!awt) return 0;
  return awt; // stored as-is; menu converts display only
}

} // namespace grinch
