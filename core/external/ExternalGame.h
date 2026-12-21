// External game state and actions, provided by the Java agent over a loopback TCP socket.
//
//   wire (big-endian frames): [i32 magic 'GRN1'][i32 bodyLen][body]
//     body[0] 'S' snapshot   -- full game state, decoded into a GameSnapshot
//               (see Agent.runSnapshot for the exact field layout)
//     body[0] 'B' volume    -- 48x64x48 block-name palette around the player
//     body[0] 'R' reply     -- "pong" (latency probe) / "block <name>" (async query)
//   commands: one ASCII line each ("attack 123 1", "rot -90 12 1", "ping", ...),
//             UTF-8 + '\n'. Queued and drained by a writer thread so the render
//             thread never blocks on the socket.
//
// Block queries answer from the volume cache; positions outside it fall back to
// an async agent query ("block x y z" -> 'R block <name>') with a small cache.
#pragma once
#include "core/game.h"
#include "core/util.h"
#include <winsock2.h> // SOCKET (game.h pulls lean windows.h first)
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>

namespace grinch::ext {

class ExternalGame : public Game {
public:
  ExternalGame();
  ~ExternalGame() override;

  // Bind 127.0.0.1:<preferredPort> (then +1..+9 on busy) and start the
  // accept/reader + writer threads. Returns the bound port, or 0 on failure.
  int startListen(int preferredPort = 7866);
  void stop();

  bool connected() const { return connSock_.load() != INVALID_SOCKET_VALUE; }
  int  port() const { return port_; }

  // Latest decoded snapshot (thread-safe copy-out; call from the render thread
  // as the Client snapshot provider).
  void copySnapshot(GameSnapshot& out);

  // Drain executeOnGameThread tasks -- call on the render thread every frame.
  void runTasks();

  // ---- Game interface (actions -> ASCII commands; queries -> caches)
  void attack(uint64_t entityHandle) override;
  void swapAttack(uint64_t entityHandle, int slot, bool swapBack) override;
  void leftClick() override;
  void useItem() override;
  void useItemOn(Vec3 hit, Vec3 blockPos, int dir) override;
  void setRotation(float yaw, float pitch, bool instant) override;
  bool aimToward(float yaw, float pitch, float rateY, float rateP) override;
  bool aimAtEntity(uint64_t handle, const Vec3& offset, float yawJitter, float rateY, float rateP) override;
  void silentBegin(float yaw, float pitch) override;
  void silentEnd() override;
  void silentCommit() override;
  void setKey(int glfwKeyOrVk, bool down) override;
  void piercingAttack() override;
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

  void scaleVelocity(float fx, float fy, float fz) override;
  bool setFreecam(bool on, float speed, float vertical, bool freezeBody) override;
  void setReach(float blocks) override;
  void setNametagsVisible(bool visible) override;
  void setChatVisible(bool visible) override;
  void setRightClickDelay(int ticks) override;
  void setNoJumpDelay(int ticks) override;
  void setGamma(float gamma) override;
  void setGraphicsFast(bool fast) override;
  void setHideGui(bool hide) override;
  void setWeather(float rain, float thunder) override;
  int  destroyStage() override;
  uint64_t crosshairEntity() override;
  int  blockIndexAt(const Vec3& pos, const std::vector<std::string>& names) override;
  std::string blockNameAt(const Vec3& pos) override;
  void blockScanSections(const Vec3& center, int range, std::vector<BlockScanSection>& out) override;
  void scanBlockSection(BlockScanSection section, const BlockScanTargets& targets, std::vector<Vec3>& out) override;
  bool blockScanBox(const Vec3& cell, const BlockScanTargets& targets, Box3& box, uint32_t& color) override;
  int  anchorChargeAt(const Vec3& pos) override;
  void setAttackSpeed(float speed) override;
  void finishDestroy() override;
  int  pingMs() override;

  // Release/re-grab the game mouse around the overlay menu (agent RPC).
  // Clear every KeyMapping the agent drives (menu opened mid-press).

private:
  bool fcOn_ = false;
  float fcSpeed_ = 0.f;
  float fcVertical_ = 0.f;
  uint64_t fcSentAt_ = 0;
  // ---- socket plumbing
  void acceptThread();     // accept -> read frames -> dispatch -> reconnect loop
  void writerThread();    // drains cmdQueue_ -> send lines
  void sendCmd(const std::string& line);    // queue a command line (no '\n' yet)
  void handleFrame(const uint8_t* body, size_t len);
  void decodeSnapshot(const uint8_t* body, size_t len);
  void decodeVolume(const uint8_t* body, size_t len);
  void decodeLive(const uint8_t* body, size_t len);
  void handleReply(const uint8_t* body, size_t len);

  // ---- block caches
  struct Volume {
    bool valid = false;
    int ox = 0, oy = 0, oz = 0, sx = 0, sy = 0, sz = 0;
    std::vector<std::string> palette; // "" = air / unloaded
    std::vector<uint8_t> cells;     // cells[(y*sz + z)*sx + x]
    uint64_t atMs = 0;              // when it arrived (cells we touched later override it)
  };
  // -2 miss, -1 air/unknown-solid, else the palette index
  int volumeNameAt(int bx, int by, int bz, std::string& nameOut);
  void queryBlockAsync(int bx, int by, int bz, uint64_t minGapMs = 400);
  // the freshest known name for a cell: the volume, unless we acted on the cell
  // after the volume arrived (then the query cache). false = unknown (query issued).
  bool knownName(int bx, int by, int bz, std::string& name);
  // we just clicked this cell (place / charge / pour): re-query it now, and keep
  // the 5 s volume from answering for it until a newer volume arrives
  void touchBlock(int bx, int by, int bz);
  void storeBlockReply(int bx, int by, int bz, const std::string& name, int charges);

  std::mutex volMtx_;
  Volume vol_;

  struct BlockQuery {
    std::string name;
    int charges = -1;      // respawn-anchor charges (-1 = not an anchor)
    uint64_t atMs = 0;
    bool pending = false;
    bool answered = false; // name/charges hold a real reply (kept while re-querying)
    uint64_t repliedMs = 0; // when the last reply landed (atMs is the last SEND)
  };
  std::mutex qMtx_;
  std::map<std::tuple<int, int, int>, BlockQuery> blockQueries_;
  std::map<std::tuple<int, int, int>, uint64_t> touched_; // cell -> when we acted on it

  // ---- state
  std::mutex snapMtx_;
  GameSnapshot snap_;          // latest decoded snapshot
  std::atomic<int> crosshairId_{0};
  std::atomic<float> destroyProgress_{0.f};

  std::mutex taskMtx_;
  std::vector<std::function<void()>> tasks_;

  std::mutex cmdMtx_;
  std::condition_variable cmdCv_;
  std::deque<std::string> cmdQueue_;

  std::atomic<uint64_t> pingSentAtMs_{0};
  std::atomic<int> pingRttMs_{0};

  SOCKET listenSock_ = INVALID_SOCKET;
  std::atomic<SOCKET> connSock_{INVALID_SOCKET};
  static constexpr SOCKET INVALID_SOCKET_VALUE = INVALID_SOCKET;
  int port_ = 0;
  std::thread acceptTh_, writerTh_;
  std::atomic<bool> stopping_{false};
  // snapshot layout version; must match Agent.SNAPSHOT_PROTO
  static constexpr uint32_t kSnapshotProto = 0x47524E09u;
  std::atomic<bool> agentMismatch_{false}; // decode thread -> render thread
  std::atomic<int> hookState_{0};          // 1 tick hook ok, 2 unavailable (reader -> render)
  bool mismatchNotified_ = false;          // render thread only
};

} // namespace grinch::ext
