// GRINCH Minecraft API: high-level JNI wrappers over the generated 1.21.11 names.
// All access happens on the render thread (our wglSwapBuffers hook context).
#pragma once
#include "core/interop/jvm.h"
#include "core/interop/mc_names.h"
#include "core/game.h"
#include <mutex>
#include <utility>
#include <vector>

namespace grinch::mc {

bool init();              // resolve every class/field/method id; false on any failure
bool ready();             // initialized and a game instance exists

// Local-ref frame management: wrap the whole render frame (snapshot + behaviors + menu).
bool frameBegin();
void frameEnd();

// ---- singletons (local refs, valid within the current frame) ----
jobject mc();             // Minecraft
jobject player();         // LocalPlayer (null if not in game)
jobject level();          // ClientLevel
jobject options();        // Options
jobject gameMode();       // MultiPlayerGameMode
jobject window();         // blaze3d Window
jobject server();         // IntegratedServer (null on menus)

// ---- reads ----
Vec3    vec3(jobject v);
Vec2    vec2(jobject v);
float   getFloat(jobject obj, jfieldID f);
double  getDouble(jobject obj, jfieldID f);
int     getInt(jobject obj, jfieldID f);
bool    getBool(jobject obj, jfieldID f);
jobject callObj(jobject obj, jmethodID m);
float   callFloat(jobject obj, jmethodID m);
int     callInt(jobject obj, jmethodID m);
bool    callBool(jobject obj, jmethodID m);

std::string entityTypeName(jobject entity);  // "minecraft:zombie"
std::string itemStackName(jobject stack);    // "minecraft:diamond_sword"
EntKind classify(jobject entity, const std::string& typeName);

// ---- the full frame snapshot ----
void buildSnapshot(GameSnapshot& snap);
// Entity handle pool: stable uint64 handles across frames for the same jobject.
uint64_t handleFor(jobject entity, bool* isNew);
void pruneHandles();
jobject handleEntity(uint64_t handle);
void fillActivityIdentity(jobject entity, jobject self, EntityInfo& out);
uint64_t activityProtocolRevision();
int activityObserverStatus();
void setActivityObserver(bool enabled);
bool readActivityEvents(uint64_t& cursor, std::vector<activity::Event>& out, bool& gap);

// ---- helpers shared with behaviors ----
bool holdingWeapon(const GameSnapshot& s);
bool holdingBlockLike(const GameSnapshot& s);
bool blockAtWorld(const Vec3& pos);
void setKeybindDown(const char* settingIdOwner, int key, bool down); // via KeyMapping setDown
void setMouseGrabbed(bool grabbed); // menu: release (false) / grab (true) the game cursor

// netty channel pause (FakeLag)
void pauseServerReads(bool pause);

// friend list (persisted) -- type lives in core/friends.h

} // namespace grinch::mc

// Internal-mode Game implementation (JNI actions).
namespace grinch {
class InternalGame : public Game {
public:
  void attack(uint64_t handle) override;
  void swapAttack(uint64_t handle, int slot, bool swapBack) override;
  void leftClick() override;
  void useItem() override;
  void piercingAttack() override;
  void useItemOn(Vec3 hit, Vec3 blockPos, int dir) override;
  void setRotation(float yaw, float pitch, bool instant) override;
  void setKey(int key, bool down) override;
  void jump() override;
  void setSprint(bool on) override;
  void dropHeld(bool all) override;
  void clickSlot(int slotIdx, int button, const char* clickType) override;
  void setHotbar(int idx) override;
  void closeScreen() override;
  void setTimer(float rate) override;
  void sendChat(const std::string& msg) override;
  bool blockAt(const Vec3& pos) override;
  void holdFakeLag(bool on) override;
  void executeOnGameThread(std::function<void()> fn) override;
  // feature actions
  void scaleVelocity(float fx, float fy, float fz) override;
  bool setFreecam(bool on, float speed, float vertical, bool freezeBody) override;
#ifdef GRINCH_FABRIC_STARTUP
  void updateFreecamCamera(jobject camera);
  bool turnFreecam(jobject entity, double dx, double dy);
#endif
  void setReach(float blocks) override;
  void setNametagsVisible(bool visible) override;
  void setChatVisible(bool visible) override;
  void setRightClickDelay(int ticks) override;
  void setNoJumpDelay(int ticks) override;
  void setGamma(float gamma) override;
  void setGraphicsFast(bool fast) override;
  void setWeather(float rain, float thunder) override;
  void setHideGui(bool hide) override;
  int destroyStage() override;
  uint64_t crosshairEntity() override;
  int blockIndexAt(const Vec3& pos, const std::vector<std::string>& names) override;
  std::string blockNameAt(const Vec3& pos) override;
  void blockScanSections(const Vec3& center, int range, std::vector<BlockScanSection>& out) override;
  void scanBlockSection(BlockScanSection section, const BlockScanTargets& targets, std::vector<Vec3>& out) override;
  bool blockScanBox(const Vec3& cell, const BlockScanTargets& targets, Box3& box, uint32_t& color) override;
  int anchorChargeAt(const Vec3& pos) override;
  void setAttackSpeed(float speed) override;
  void finishDestroy() override;
  int pingMs() override { return 0; }
  unsigned activityCapabilities() override;
  uint64_t activityWorld() override;
  activity::SectionRange primeSections() override;
  bool loadedActivityChunks(std::vector<activity::Chunk>& out) override;
  bool readActivityChunk(activity::Chunk chunk, activity::ChunkSample& out) override;
  bool localMessage(const std::string& text) override;
  void activityObserver(bool enabled) override;
  bool activityEvents(uint64_t& cursor, std::vector<activity::Event>& out, bool& gap) override;
  void silentBegin(float yaw, float pitch) override;
  void silentEnd() override;
  void silentCommit() override { silentSaved_ = false; }
private:
  bool silentSaved_ = false; // live rotation saved by silentBegin (render thread)
  float sYaw_ = 0, sPitch_ = 0, sYawO_ = 0, sPitchO_ = 0;
  // hidden name tags: real teams whose tags are off -> their own setting (global refs)
  jobject tagBoard_ = nullptr;
  std::vector<std::pair<jobject, jobject>> tagTeams_;
  void clearTagTeams();
  // Freecam state belongs to the render thread.
  bool seedFreecam(jobject m, jobject pl);
  void moveFreecam(jobject m, jobject options, float speed, float vertical);
  void freecamLeave();
#ifdef GRINCH_FABRIC_STARTUP
  bool freecamWorldMatches(jobject m);
  bool freezeFreecamBody(bool freeze);
  jobject fcBlankInput_ = nullptr;
  float fcSpeed_ = 0, fcVertical_ = 0;
#else
  bool freecamEnter(jobject m, jobject pl, jobject lv);
  float fcBodyYaw_ = 0, fcBodyPitch_ = 0, fcPinPitch_ = 0;
  int fcTick_ = 0;
#endif
  bool canClick();
  void gameClick(bool left, jobject aim);
  jobject missHit();
  jobject missHit_ = nullptr;
  jobject fcCam_ = nullptr; // desktop mode's stand-in camera entity
  jobject fcPlayer_ = nullptr, fcLevel_ = nullptr, fcInput_ = nullptr, fcPerspective_ = nullptr;
  float fcYaw_ = 0, fcPitch_ = 0;
  double fcX_ = 0, fcY_ = 0, fcZ_ = 0;
  uint64_t fcLastUs_ = 0;
};
// Drain the executeOnGameThread queue; call once per frame on the game thread.
void runGameThreadQueue();
} // namespace grinch
