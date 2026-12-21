// GRINCH external engine implementation (see ExternalGame.h).
#include "core/external/ExternalGame.h"
#include "core/client.h"
#include "core/friends.h"
#include "core/theme.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstring>
#include <cmath>

namespace grinch::ext {

// ---------------------------------------------------------------- byte reader
// Big-endian, bounds-checked. Java's DataOutputStream.writeUTF is modified
// UTF-8 (surrogate pairs as two 3-byte sequences, U+0000 as C0 80).
struct Rd {
  const uint8_t* p;
  size_t n, pos = 0;
  bool ok = true;
  Rd(const uint8_t* body, size_t len) : p(body), n(len) {}
  bool more() const { return ok && pos < n; }
  void need(size_t k) { if (pos + k > n) ok = false; }

  uint8_t u8() { need(1); if (!ok) return 0; return p[pos++]; }
  uint16_t u16() { need(2); if (!ok) return 0; uint16_t v = (uint16_t)((p[pos] << 8) | p[pos + 1]); pos += 2; return v; }
  int32_t i32() { need(4); if (!ok) return 0; uint32_t v = ((uint32_t)p[pos] << 24) | ((uint32_t)p[pos + 1] << 16) | ((uint32_t)p[pos + 2] << 8) | p[pos + 3]; pos += 4; return (int32_t)v; }
  uint32_t u32() { return (uint32_t)i32(); }
  int64_t i64() { need(8); if (!ok) return 0; uint64_t v = 0; for (int i = 0; i < 8; i++) v = (v << 8) | p[pos + i]; pos += 8; return (int64_t)v; }
  float f32() { uint32_t b = u32(); float f; memcpy(&f, &b, 4); return f; }
  // x, y, z read IN ORDER: Vec3(f32(), f32(), f32()) leaves the order to the
  // compiler, and MSVC evaluates right to left -- every decoded position had x and
  // z swapped (wrong blocks, wrong aim, wrong ESP in the agent-backed modes)
  Vec3 v3() { float x = f32(); float y = f32(); float z = f32(); return Vec3(x, y, z); }
  Vec2 v2() { float a = f32(); float b = f32(); return Vec2(a, b); }

  // Java modified UTF-8 -> UTF-8 std::string.
  std::string utf() {
    uint16_t len = u16();
    if (!ok || pos + len > n) { ok = false; return {}; }
    const uint8_t* s = p + pos;
    size_t sz = len;
    pos += len;
    std::string out;
    out.reserve(sz);
    for (size_t i = 0; i < sz;) {
      uint8_t c = s[i];
      if (c < 0x80) {
        out += (char)c;
        i++;
      } else if ((c & 0xE0) == 0xC0 && i + 1 < sz) { // 2-byte (incl. C0 80 = U+0000)
        uint32_t cp = ((uint32_t)(c & 0x1F) << 6) | (s[i + 1] & 0x3F);
        if (cp < 0x80) out += (char)cp;
        else { out += (char)c; out += (char)s[i + 1]; }
        i += 2;
      } else if ((c & 0xF0) == 0xE0 && i + 2 < sz) { // 3-byte, possibly a surrogate half
        uint32_t cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 5 < sz && (s[i + 3] & 0xF0) == 0xE0) {
          uint32_t lo = ((uint32_t)(s[i + 3] & 0x0F) << 12) | ((uint32_t)(s[i + 4] & 0x3F) << 6) | (s[i + 5] & 0x3F);
          if (lo >= 0xDC00 && lo <= 0xDFFF) { // recombine the pair into one codepoint
            uint32_t uni = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            out += (char)(0xF0 | (uni >> 18));
            out += (char)(0x80 | ((uni >> 12) & 0x3F));
            out += (char)(0x80 | ((uni >> 6) & 0x3F));
            out += (char)(0x80 | (uni & 0x3F));
            i += 6;
            continue;
          }
        }
        if (cp < 0xD800 || cp > 0xDFFF) { // lone BMP char (or stray surrogate: dropped)
          out += (char)c; out += (char)s[i + 1]; out += (char)s[i + 2];
        }
        i += 3;
      } else {
        out += '?'; // malformed byte: skip
        i++;
      }
    }
    return out;
  }
};

// ---------------------------------------------------------------- classify (mirrors mcapi.cpp)
static EntKind classify(int cls, const std::string& typeName) {
  if (cls == 0) return EntKind::Player;
  if (cls == 1) return EntKind::Item;
  if (cls == 3) { // non-living
    if (contains(typeName, "fireball") || contains(typeName, "firework") || contains(typeName, "shulker_bullet") ||
        contains(typeName, "dragon_fireball") || contains(typeName, "wind_charge") || contains(typeName, "wither_skull"))
      return EntKind::Fireball;
    if (contains(typeName, "arrow") || contains(typeName, "trident") || contains(typeName, "snowball") ||
        contains(typeName, "ender_pearl") || contains(typeName, "egg") || contains(typeName, "potion"))
      return EntKind::Projectile;
    if (contains(typeName, "end_crystal")) return EntKind::Crystal;
    return EntKind::Other;
  }
  static const char* hostile[] = {
    "zombie", "skeleton", "creeper", "spider", "enderman", "witch", "blaze", "piglin", "hoglin", "zoglin", "drowned",
    "husk", "stray", "phantom", "pillager", "vindicator", "ravager", "evoker", "vex", "guardian", "elder_guardian",
    "shulker", "silverfish", "slime", "magma_cube", "ghast", "wither_skeleton", "zombie_villager", "breeze",
    "bogged", "creaking", "wither", "ender_dragon", "illusioner", "giant"
  };
  for (const char* h : hostile) if (contains(typeName, h)) return EntKind::Hostile;
  return EntKind::Passive;
}

// Air-like block names (the game's isAir): the volume palette keeps them as names.
static bool airLike(const std::string& n) {
  return n.empty() || n == "air" || n == "cave_air" || n == "void_air";
}

// Held-item classification (mirrors mcapi fillPlayer).
static void classifyHeld(PlayerInfo& p) {
  int hi = std::max(0, std::min(8, p.hotbarIndex));
  const ItemStackInfo& held = p.hotbar[hi];
  if (held.empty) return;
  p.heldName = held.itemName;
  bool axesAreWeapons = false;
  Module* om = client().mm().byId("options");
  axesAreWeapons = om && om->enabled.load() && om->bval("options-axes-are-weapons");
  p.holdingWeapon = contains(held.itemName, "sword") || contains(held.itemName, "trident") ||
                   contains(held.itemName, "mace") ||
                   (axesAreWeapons && contains(held.itemName, "axe"));
  p.holdingBlock = contains(held.itemName, "block") || contains(held.itemName, "wool") || contains(held.itemName, "planks") ||
                  contains(held.itemName, "dirt") || contains(held.itemName, "stone") || contains(held.itemName, "sand") ||
                  contains(held.itemName, "glass") || contains(held.itemName, "obsidian") || contains(held.itemName, "wood") ||
                  contains(held.itemName, "cobblestone");
  p.holdingProjectile = contains(held.itemName, "pearl") || contains(held.itemName, "snowball") ||
                        contains(held.itemName, "egg") || contains(held.itemName, "bow") ||
                        contains(held.itemName, "trident") || contains(held.itemName, "potion") ||
                        contains(held.itemName, "crossbow");
}

static void readGear(Rd& r, GearInfo& g) {
  for (auto& a : g.armor) a = r.utf();
  g.protection = r.u8(); g.fireProt = r.u8(); g.featherFall = r.u8(); g.projProt = r.u8(); g.blastProt = r.u8();
  g.sharpness = r.u8(); g.power = r.u8(); g.density = r.u8(); g.breach = r.u8();
  g.strength = r.u8(); g.weakness = r.u8();
}

static ItemStackInfo readStack(Rd& r) {
  ItemStackInfo s;
  uint8_t empty = r.u8();
  if (empty || !r.ok) return s; // 1 = empty stack
  s.empty = false;
  s.itemName = r.utf();
  s.display = r.utf();
  s.count = r.i32();
  s.damage = r.f32();
  s.enchanted = r.u8() != 0;
  return s;
}

// ---------------------------------------------------------------- lifecycle
ExternalGame::ExternalGame() = default;

ExternalGame::~ExternalGame() { stop(); }

int ExternalGame::startListen(int preferredPort) {
  WSADATA wd;
  if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return 0;

  listenSock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listenSock_ == INVALID_SOCKET) return 0;
  int one = 1;
  // Use an exclusive bind. Another GRINCH instance's sockets
  // on this port must force the +1..+9 walk, not a silent shared bind
  setsockopt(listenSock_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof(one));

  int bound = 0;
  for (int port = preferredPort; port < preferredPort + 10 && !bound; port++) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7F000001); // 127.0.0.1 only
    addr.sin_port = htons((u_short)port);
    if (bind(listenSock_, (sockaddr*)&addr, sizeof(addr)) == 0) { bound = port; break; }
  }
  if (!bound || listen(listenSock_, 1) == SOCKET_ERROR) {
    closesocket(listenSock_);
    listenSock_ = INVALID_SOCKET;
    return 0;
  }
  port_ = bound;

  stopping_.store(false);
  acceptTh_ = std::thread(&ExternalGame::acceptThread, this);
  writerTh_ = std::thread(&ExternalGame::writerThread, this);
  return port_;
}

void ExternalGame::stop() {
  if (stopping_.exchange(true)) return;
  cmdCv_.notify_all();
  // writer first: its last pass flushes what module teardown just queued (timer
  // back to 1.0, fake-lag released, keys up) over the still-open socket --
  // closing first dropped those, leaving the world at a changed tick rate
  if (writerTh_.joinable()) writerTh_.join();
  SOCKET l = listenSock_;
  listenSock_ = INVALID_SOCKET;
  if (l != INVALID_SOCKET) closesocket(l);
  SOCKET c = connSock_.exchange(INVALID_SOCKET);
  if (c != INVALID_SOCKET) { shutdown(c, SD_BOTH); closesocket(c); }
  if (acceptTh_.joinable()) acceptTh_.join();
}

// ---------------------------------------------------------------- threads
void ExternalGame::acceptThread() {
  while (!stopping_.load()) {
    SOCKET l = listenSock_;
    if (l == INVALID_SOCKET) return;
    sockaddr_in peer{};
    int plen = sizeof(peer);
    SOCKET s = accept(l, (sockaddr*)&peer, &plen);
    if (s == INVALID_SOCKET) return; // listener closed
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));

    SOCKET old = connSock_.exchange(s);
    if (old != INVALID_SOCKET) { shutdown(old, SD_BOTH); closesocket(old); }
    dlogf("ext: agent connected (port %d)", port_);

    { // commands queued while offline would be stale now
      std::lock_guard<std::mutex> lk(cmdMtx_);
      cmdQueue_.clear();
      cmdCv_.notify_all();
    }

    uint8_t hdr[8];
    bool open = true;
    while (open && !stopping_.load()) {
      auto rd = [&](void* buf, int len) -> bool {
        char* b = (char*)buf;
        int got = 0;
        while (got < len) {
          int r = recv(s, b + got, len - got, 0);
          if (r <= 0) return false;
          got += r;
        }
        return true;
      };
      if (!rd(hdr, 8)) break;
      uint32_t magic = ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
      uint32_t len = ((uint32_t)hdr[4] << 24) | ((uint32_t)hdr[5] << 16) | ((uint32_t)hdr[6] << 8) | hdr[7];
      if (magic != 0x47524E31u || len == 0 || len > (8u << 20)) { open = false; break; }
      std::vector<uint8_t> body(len);
      if (!rd(body.data(), (int)len)) { open = false; break; }
      handleFrame(body.data(), len);
    }
    SOCKET was = connSock_.exchange(INVALID_SOCKET);
    if (was == s) { shutdown(s, SD_BOTH); closesocket(s); }
    dlogf("ext: agent disconnected");
    if (stopping_.load()) return;
    Sleep(500); // the agent's reconnect backoff is 2 s
  }
}

void ExternalGame::writerThread() {
  for (bool last = false; !last;) {
    std::deque<std::string> out;
    {
      std::unique_lock<std::mutex> lk(cmdMtx_);
      cmdCv_.wait_for(lk, std::chrono::milliseconds(200), [this] { return stopping_.load() || !cmdQueue_.empty(); });
      last = stopping_.load(); // the final pass still sends what's queued
      out.swap(cmdQueue_);
    }
    SOCKET s = connSock_.load();
    if (s == INVALID_SOCKET || out.empty()) continue;

    std::string blob;
    for (auto& l : out) { blob += l; blob += '\n'; }
    const char* b = blob.data();
    int len = (int)blob.size(), sent = 0;
    while (sent < len) {
      int r = ::send(s, b + sent, len - sent, 0);
      if (r <= 0) { // broken pipe: wake the reader (it reaps the socket), keep serving
        SOCKET was = connSock_.exchange(INVALID_SOCKET);
        if (was == s) { shutdown(s, SD_BOTH); closesocket(s); }
        break;
      }
      sent += r;
    }
  }
}

void ExternalGame::sendCmd(const std::string& line) {
  std::lock_guard<std::mutex> lk(cmdMtx_);
  if (cmdQueue_.size() > 256) cmdQueue_.pop_front(); // drop-oldest under pressure
  cmdQueue_.push_back(line);
  cmdCv_.notify_one();
}

// ---------------------------------------------------------------- frame dispatch
void ExternalGame::handleFrame(const uint8_t* body, size_t len) {
  if (!len) return;
  switch (body[0]) {
    case 'S': decodeSnapshot(body, len); break;
    case 'B': decodeVolume(body, len); break;
    case 'L': decodeLive(body, len); break;
    case 'R': handleReply(body, len); break;
    default: break;
  }
}

// every game frame: the view between snapshots, so modules decide from where the player looks now
void ExternalGame::decodeLive(const uint8_t* body, size_t len) {
  Rd r(body + 1, len - 1);
  float yaw = r.f32(), pitch = r.f32();
  Vec3 eye = r.v3();
  float camYaw = r.f32(), camPitch = r.f32();
  if (!r.ok) return;
  std::lock_guard<std::mutex> lk(snapMtx_);
  if (!snap_.inGame) return;
  snap_.self.yaw = yaw;
  snap_.self.pitch = pitch;
  snap_.cameraEye = eye;
  snap_.cameraYaw = camYaw;
  snap_.cameraPitch = camPitch;
}

void ExternalGame::decodeVolume(const uint8_t* body, size_t len) {
  Rd r(body + 1, len - 1);
  Volume v;
  v.ox = r.i32(); v.oy = r.i32(); v.oz = r.i32();
  v.sx = r.i32(); v.sy = r.i32(); v.sz = r.i32();
  uint16_t pc = r.u16();
  if (!r.ok || v.sx <= 0 || v.sy <= 0 || v.sz <= 0 ||
      (int64_t)v.sx * v.sy * v.sz > (64 * 1024 * 1024) || pc == 0) return;
  v.palette.resize(pc);
  for (int i = 0; i < pc; i++) v.palette[i] = r.utf();
  size_t cells = (size_t)v.sx * v.sy * v.sz;
  if (!r.ok || r.pos + cells > r.n) return;
  v.cells.assign(body + 1 + r.pos, body + 1 + r.pos + cells);
  v.valid = true;
  v.atMs = nowMs();
  std::lock_guard<std::mutex> lk(volMtx_);
  vol_ = std::move(v);
}

void ExternalGame::decodeSnapshot(const uint8_t* body, size_t len) {
  Rd r(body + 1, len - 1);
  GameSnapshot s; // fresh every frame (mirrors internal buildSnapshot)
  s.time = nowMs();

  // Layout version (Agent.SNAPSHOT_PROTO). The agent loads once per game JVM, so
  // an older one stays in a running game after GRINCH is rebuilt; reading its
  // frames with the new layout would misalign every field. Drop them and ask
  // for a restart instead.
  if (r.i32() != (int32_t)kSnapshotProto) {
    if (!agentMismatch_.exchange(true)) dlogf("ext: agent snapshot layout mismatch -- restart Minecraft");
    return;
  }
  agentMismatch_ = false;
  (void)r.i64(); // agent wall-clock time: consumed, steady clock used instead
  s.fps = r.i32();
  bool inGame = r.u8() != 0;
  s.onScreen = r.u8() != 0;
  s.inGame = inGame;
  s.windowW = r.i32();
  s.windowH = r.i32();
  if (!r.ok) return;

  if (inGame) {
    s.tickDelta = r.f32();
    s.cameraEye = r.v3();
    s.cameraYaw = r.f32();
    s.cameraPitch = r.f32();
    s.fovY = r.f32();
    crosshairId_.store(r.i32());
    destroyProgress_.store(r.f32());

    // ---- self
    PlayerInfo& p = s.self;
    p.pos = r.v3();
    p.prevPos = r.v3();
    p.eye = r.v3();
    p.velocity = r.v3();
    p.yaw = r.f32();
    p.pitch = r.f32();
    p.health = r.f32();
    p.maxHealth = r.f32();
    p.absorption = r.f32();
    p.armor = r.f32();
    p.food = r.i32();
    p.hurtTime = r.i32();
    p.hotbarIndex = r.i32();
    uint8_t flags = r.u8();
    p.onGround = (flags & 1) != 0;
    p.sprinting = (flags & 2) != 0;
    p.sneaking = (flags & 4) != 0;
    p.usingItem = (flags & 8) != 0;
    p.inWater = (flags & 16) != 0;
    p.burning = (flags & 32) != 0;
    p.teamColor = (uint32_t)r.i32();
    uint8_t selfTeamIdx = r.u8();
    p.ping = r.i32();
    p.toughness = r.f32();
    p.resistance = r.u8();
    p.blastEpf = r.u8();
    readGear(r, p.gear);
    p.id = r.i32();
    s.difficulty = r.u8();
    p.attackStrength = r.f32();
    p.fallDistance = r.f32();
    for (int i = 0; i < 9; i++) p.hotbar[i] = readStack(r);
    for (int i = 0; i < 27; i++) p.mainInv[i] = readStack(r);
    p.offhand = readStack(r);
    classifyHeld(p);
    if (!r.ok) return;

    // ---- entities
    uint16_t ec = r.u16();
    s.entities.reserve(std::min<size_t>(ec, 1024));
    for (uint16_t i = 0; i < ec && r.ok; i++) {
      EntityInfo e;
      e.id = r.i32();
      int cls = r.u8();
      e.pos = r.v3();
      e.prevPos = r.v3();
      e.yaw = r.f32();
      e.pitch = r.f32();
      e.health = r.f32();
      e.maxHealth = r.f32();
      e.armor = r.f32();
      e.absorption = r.f32();
      e.hurtTime = r.i32();
      e.stackCount = r.i32();
      uint8_t ef = r.u8();
      e.invisible = (ef & 1) != 0;
      e.sprinting = (ef & 2) != 0;
      e.onGround = (ef & 4) != 0;
      e.dead = (ef & 8) != 0;
      e.sneaking = (ef & 16) != 0;
      e.usingItem = (ef & 32) != 0;
      e.blocking = (ef & 64) != 0;
      e.size = r.v2();
      e.name = r.utf();
      e.typeName = r.utf();
      e.teamColor = (uint32_t)r.i32();
      uint8_t tIdx = r.u8();
      e.ageTicks = r.i32();
      e.uuidVersion = (int8_t)r.u8();
      e.inTab = r.u8() != 0;
      e.tabLatency = r.i32();
      e.tabGameMode = (int8_t)r.u8();
      e.toughness = r.f32();
      e.resistance = r.u8();
      e.blastEpf = r.u8();
      e.mainHand = r.utf();
      e.offHand = r.utf();
      readGear(r, e.gear);
      { uint32_t hi = (uint32_t)r.i32(), lo = (uint32_t)r.i32(); e.dmgStamp = (int64_t)(((uint64_t)hi << 32) | lo); }
      e.dmgType = r.utf();
      e.dmgAttacker = r.i32();
      e.dmgDirect = r.i32();
      e.dmgHasPos = r.u8() != 0;
      if (e.dmgHasPos) { float x = r.f32(), y = r.f32(), z = r.f32(); e.dmgPos = Vec3(x, y, z); }
      if (!r.ok) return;

      e.kind = classify(cls, e.typeName);
      e.handle = (uint64_t)e.id; // external handles are the network entity ids
      e.distance = e.pos.distTo(s.cameraEye);
      if (e.kind == EntKind::Player) {
        e.friend_ = !e.name.empty() && friends.isFriend(e.name);
        e.teammate = selfTeamIdx != 0 && tIdx == selfTeamIdx;
      }
      s.entities.push_back(e);
      if (e.kind == EntKind::Item) s.items.push_back(e);
    }

    // ---- level player names (anti-bot)
    uint16_t pn = r.u16();
    for (uint16_t i = 0; i < pn && r.ok; i++) s.playerNames.push_back(r.utf());

    // ---- chat
    uint16_t cn = r.u16();
    s.chat.reserve(std::min<size_t>(cn, 64));
    for (uint16_t i = 0; i < cn && r.ok; i++) {
      ChatLine cl;
      cl.addedTime = (uint64_t)r.i64();
      cl.text = r.utf();
      s.chat.push_back(std::move(cl));
    }

    // ---- open container (agent sends 0/0/0 when no container screen is up)
    int cid = r.i32();
    int csize = r.i32();
    uint16_t sn = r.u16();
    if (s.onScreen) {
      s.openContainerId = cid;
      s.openContainerSize = csize;
      s.containerSlots.reserve(std::min<size_t>(sn, 128));
      for (uint16_t i = 0; i < sn && r.ok; i++) s.containerSlots.push_back(readStack(r));
    }
    if (!r.ok) return;
  }

  std::lock_guard<std::mutex> lk(snapMtx_);
  snap_ = std::move(s);
}

void ExternalGame::handleReply(const uint8_t* body, size_t len) {
  Rd r(body + 1, len - 1);
  std::string text = r.utf();
  if (startsWith(text, "hook ")) { // tick hook state, sent by the agent on connect
    bool ok = text == "hook ok";
    hookState_ = ok ? 1 : 2;
    dlogf("ext: tick hook %s", text.c_str() + 5);
    return;
  }
  if (startsWith(text, "pong")) {
    uint64_t sent = pingSentAtMs_.load();
    if (sent) pingRttMs_.store((int)std::min<uint64_t>(10000, nowMs() - sent));
    return;
  }
  if (startsWith(text, "block ")) {
    // "block x y z name [charges]" (name may be empty = air; charges only for
    // respawn anchors -- registry names never contain spaces)
    std::string rest = text.substr(6);
    size_t s1 = rest.find(' ');
    if (s1 == std::string::npos) return;
    size_t s2 = rest.find(' ', s1 + 1);
    if (s2 == std::string::npos) return;
    size_t s3 = rest.find(' ', s2 + 1);
    if (s3 == std::string::npos) return;
    int bx = atoi(rest.substr(0, s1).c_str());
    int by = atoi(rest.substr(s1 + 1, s2 - s1 - 1).c_str());
    int bz = atoi(rest.substr(s2 + 1, s3 - s2 - 1).c_str());
    std::string name = rest.substr(s3 + 1);
    int charges = -1;
    size_t s4 = name.find(' ');
    if (s4 != std::string::npos) {
      charges = atoi(name.substr(s4 + 1).c_str());
      name.resize(s4);
    }
    storeBlockReply(bx, by, bz, name, charges);
  }
}

void ExternalGame::copySnapshot(GameSnapshot& out) {
  // tick hook status, once per connection
  int hs = hookState_.exchange(0);
  if (hs == 1) client().notify("Tick hook active: silent aim reaches the server", theme::GREEN, 4.f);
  else if (hs == 2) client().notify("Tick hook unavailable (restart Minecraft)", 0xFFE5A50Au, 5.f);
  // render thread: tell the user once (toasts live on this thread) per mismatch
  if (agentMismatch_.load()) {
    if (!mismatchNotified_) {
      client().notify("Restart Minecraft: it has an older GRINCH agent loaded", 0xFFE5A50Au, 8.f);
      mismatchNotified_ = true;
    }
  } else {
    mismatchNotified_ = false;
  }
  std::lock_guard<std::mutex> lk(snapMtx_);
  bool focused = out.windowFocused; // mode-managed
  GameSnapshot tmp = snap_; // copy under the lock
  out = std::move(tmp);
  out.windowFocused = focused;
}

void ExternalGame::runTasks() {
  std::vector<std::function<void()>> q;
  {
    std::lock_guard<std::mutex> lk(taskMtx_);
    q.swap(tasks_);
  }
  for (auto& f : q) f();
}

void ExternalGame::executeOnGameThread(std::function<void()> fn) {
  std::lock_guard<std::mutex> lk(taskMtx_);
  tasks_.push_back(std::move(fn));
  if (tasks_.size() > 256) tasks_.erase(tasks_.begin());
}

// ---------------------------------------------------------------- block caches
int ExternalGame::volumeNameAt(int bx, int by, int bz, std::string& nameOut) {
  std::lock_guard<std::mutex> lk(volMtx_);
  if (!vol_.valid) return -2;
  int lx = bx - vol_.ox, ly = by - vol_.oy, lz = bz - vol_.oz;
  if (lx < 0 || ly < 0 || lz < 0 || lx >= vol_.sx || ly >= vol_.sy || lz >= vol_.sz) return -2;
  uint8_t idx = vol_.cells[(size_t)(ly * vol_.sz + lz) * vol_.sx + lx];
  if (idx >= vol_.palette.size()) return -2;
  nameOut = vol_.palette[idx];
  return idx;
}

void ExternalGame::queryBlockAsync(int bx, int by, int bz, uint64_t minGapMs) {
  auto key = std::make_tuple(bx, by, bz);
  uint64_t now = nowMs();
  {
    std::lock_guard<std::mutex> lk(qMtx_);
    auto it = blockQueries_.find(key);
    if (it != blockQueries_.end() && now - it->second.atMs < minGapMs) return; // rate-limited
    if (it == blockQueries_.end() && blockQueries_.size() > 8192) blockQueries_.clear();
    BlockQuery& q = blockQueries_[key];
    q.pending = true;
    q.atMs = now;
  }
  char buf[96];
  snprintf(buf, sizeof(buf), "block %d %d %d", bx, by, bz);
  sendCmd(buf);
}

void ExternalGame::storeBlockReply(int bx, int by, int bz, const std::string& name, int charges) {
  std::lock_guard<std::mutex> lk(qMtx_);
  auto& q = blockQueries_[std::make_tuple(bx, by, bz)];
  q.name = name;
  q.charges = charges;
  q.pending = false;
  q.answered = true;
  q.atMs = nowMs();
  q.repliedMs = q.atMs;
}

void ExternalGame::touchBlock(int bx, int by, int bz) {
  {
    std::lock_guard<std::mutex> lk(qMtx_);
    if (touched_.size() > 1024) touched_.clear();
    touched_[std::make_tuple(bx, by, bz)] = nowMs();
  }
  // queued right behind the click, so the agent answers with the post-click state
  queryBlockAsync(bx, by, bz, 0);
}

bool ExternalGame::knownName(int bx, int by, int bz, std::string& name) {
  auto key = std::make_tuple(bx, by, bz);
  uint64_t volAt;
  {
    std::lock_guard<std::mutex> lk(volMtx_);
    volAt = vol_.valid ? vol_.atMs : 0;
  }
  {
    std::lock_guard<std::mutex> lk(qMtx_);
    auto t = touched_.find(key);
    if (t != touched_.end()) {
      if (volAt > t->second + 100) touched_.erase(t); // a newer volume already shows it
      else {
        // we just clicked / placed here: only a reply that arrived AFTER the click
        // counts. Until then the cell is unknown -- the volume and any older reply
        // still show the pre-click state (e.g. air where we just put an anchor,
        // which made the anchor modules give up before charging it).
        auto it = blockQueries_.find(key);
        if (it != blockQueries_.end() && it->second.answered && it->second.repliedMs >= t->second) {
          name = it->second.name;
          return true;
        }
        return false; // the post-click query is in flight
      }
    }
  }
  if (volumeNameAt(bx, by, bz, name) != -2) return true;
  {
    std::lock_guard<std::mutex> lk(qMtx_);
    auto it = blockQueries_.find(key);
    if (it != blockQueries_.end() && it->second.answered) { name = it->second.name; return true; }
  }
  queryBlockAsync(bx, by, bz);
  return false;
}

// ---------------------------------------------------------------- Game: actions
void ExternalGame::attack(uint64_t entityHandle) {
  char b[48];
  snprintf(b, sizeof(b), "attack %llu", (unsigned long long)entityHandle);
  sendCmd(b);
}
void ExternalGame::swapAttack(uint64_t entityHandle, int slot, bool swapBack) {
  char b[64];
  snprintf(b, sizeof(b), "swapatk %llu %d %d", (unsigned long long)entityHandle, slot, swapBack ? 1 : 0);
  sendCmd(b); // one command: the agent runs the whole swap in a single render-thread task
}
void ExternalGame::leftClick() { sendCmd("leftclick"); }
void ExternalGame::useItem() { sendCmd("use"); }
void ExternalGame::useItemOn(Vec3 hit, Vec3 blockPos, int dir) {
  char b[160];
  snprintf(b, sizeof(b), "useon %.3f %.3f %.3f %d %d %d %d",
           hit.x, hit.y, hit.z, (int)std::floor(blockPos.x), (int)std::floor(blockPos.y), (int)std::floor(blockPos.z), dir);
  sendCmd(b);
  // the clicked block (anchor charge, bucket) and the cell a placement lands in
  // change now; the block volume would show the old state for up to 5 s
  static const int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
  int bx = (int)std::floor(blockPos.x), by = (int)std::floor(blockPos.y), bz = (int)std::floor(blockPos.z);
  touchBlock(bx, by, bz);
  if (dir >= 0 && dir < 6) touchBlock(bx + kDir[dir][0], by + kDir[dir][1], bz + kDir[dir][2]);
}
void ExternalGame::setRotation(float yaw, float pitch, bool instant) {
  char b[96];
  snprintf(b, sizeof(b), "rot %.3f %.3f %d", yaw, pitch, instant ? 1 : 0);
  sendCmd(b);
}
bool ExternalGame::aimToward(float yaw, float pitch, float rateY, float rateP) {
  char b[96];
  snprintf(b, sizeof(b), "aimto %.3f %.3f %.3f %.3f", yaw, pitch, rateY, rateP);
  sendCmd(b);
  return true; // the agent steps from the live rotation each frame
}
bool ExternalGame::aimAtEntity(uint64_t handle, const Vec3& offset, float yawJitter, float rateY, float rateP) {
  char b[160];
  snprintf(b, sizeof(b), "aimat %llu %.3f %.3f %.3f %.3f %.3f %.3f", (unsigned long long)handle,
           offset.x, offset.y, offset.z, yawJitter, rateY, rateP);
  sendCmd(b);
  return true; // the agent aims from live positions each frame
}
// The agent saves/restores the LIVE rotation; these lines queue in order with
// the action between them and run back to back on the render thread.
void ExternalGame::silentBegin(float yaw, float pitch) {
  char b[64];
  snprintf(b, sizeof(b), "silent_begin %.3f %.3f", yaw, pitch);
  sendCmd(b);
  // tick hook: the next 2 movement packets also carry this aim, so the server
  // sees us looking at what we hit (the camera is untouched)
  snprintf(b, sizeof(b), "silent_hold %.3f %.3f 2", yaw, pitch);
  sendCmd(b);
}
void ExternalGame::silentEnd() { sendCmd("silent_end"); }
void ExternalGame::silentCommit() { sendCmd("silent_commit"); }
void ExternalGame::piercingAttack() { sendCmd("stab"); }
void ExternalGame::setKey(int glfwKeyOrVk, bool down) {
  char b[48];
  snprintf(b, sizeof(b), "key %d %d", glfwKeyOrVk, down ? 1 : 0);
  sendCmd(b);
}
void ExternalGame::jump() { pressJump(); }
void ExternalGame::setSprint(bool on) { sendCmd(std::string("sprint ") + (on ? "1" : "0")); }
void ExternalGame::dropHeld(bool all) { sendCmd(std::string("drop ") + (all ? "1" : "0")); }
void ExternalGame::clickSlot(int slotIdx, int button, const char* clickType) {
  char b[96];
  snprintf(b, sizeof(b), "click %d %d %s", slotIdx, button, clickType ? clickType : "PICKUP");
  sendCmd(b);
}
void ExternalGame::setHotbar(int idx) {
  char b[32];
  snprintf(b, sizeof(b), "slot %d", idx);
  sendCmd(b);
}
void ExternalGame::closeScreen() { sendCmd("close"); }
void ExternalGame::setTimer(float rate) {
  char b[48];
  snprintf(b, sizeof(b), "timer %.3f", rate);
  sendCmd(b);
}
void ExternalGame::sendChat(const std::string& msg) { sendCmd("chat " + msg); }
void ExternalGame::holdFakeLag(bool on) { sendCmd(std::string("fakelag ") + (on ? "1" : "0")); }
void ExternalGame::scaleVelocity(float fx, float fy, float fz) {
  char b[96];
  snprintf(b, sizeof(b), "velocity %.3f %.3f %.3f", fx, fy, fz);
  sendCmd(b);
}
void ExternalGame::setReach(float blocks) {
  char b[48];
  snprintf(b, sizeof(b), "reach %.3f", blocks);
  sendCmd(b);
}
void ExternalGame::setNametagsVisible(bool visible) { sendCmd(std::string("nametag ") + (visible ? "1" : "0")); }
void ExternalGame::setChatVisible(bool visible) { sendCmd(std::string("chatvis ") + (visible ? "1" : "0")); }
bool ExternalGame::setFreecam(bool on, float speed, float vertical, bool /*freezeBody*/) {
  // the agent steps it on its own: only changes go out, plus a resend now and then
  // because a reconnecting agent hands the camera back
  uint64_t now = nowMs();
  if (on == fcOn_ && speed == fcSpeed_ && vertical == fcVertical_ && now - fcSentAt_ < 1000) return on;
  fcOn_ = on;
  fcSpeed_ = speed;
  fcVertical_ = vertical;
  fcSentAt_ = now;
  char b[64];
  snprintf(b, sizeof(b), "freecam %d %.3f %.3f", on ? 1 : 0, speed, vertical);
  sendCmd(b);
  return on;
}

void ExternalGame::setRightClickDelay(int ticks) {
  char b[32];
  snprintf(b, sizeof(b), "rcdelay %d", ticks);
  sendCmd(b);
}
void ExternalGame::setNoJumpDelay(int ticks) {
  char b[32];
  snprintf(b, sizeof(b), "nojumpdelay %d", ticks);
  sendCmd(b);
}
void ExternalGame::setGamma(float gamma) {
  char b[48];
  snprintf(b, sizeof(b), "gamma %.3f", gamma);
  sendCmd(b);
}
void ExternalGame::setGraphicsFast(bool fast) { sendCmd(std::string("graphics ") + (fast ? "1" : "0")); }
void ExternalGame::setHideGui(bool hide) { sendCmd(std::string("hidegui ") + (hide ? "1" : "0")); }
void ExternalGame::setWeather(float rain, float thunder) {
  char b[64];
  snprintf(b, sizeof(b), "weather %.3f %.3f", rain, thunder);
  sendCmd(b);
}
void ExternalGame::setAttackSpeed(float speed) {
  char b[48];
  snprintf(b, sizeof(b), "atkspeed %.3f", speed);
  sendCmd(b);
}
void ExternalGame::finishDestroy() { sendCmd("destroy"); }

// ---------------------------------------------------------------- Game: queries
bool ExternalGame::blockAt(const Vec3& pos) {
  std::string name;
  if (!knownName((int)std::floor(pos.x), (int)std::floor(pos.y), (int)std::floor(pos.z), name)) return false;
  return !airLike(name);
}

std::string ExternalGame::blockNameAt(const Vec3& pos) {
  std::string name;
  if (!knownName((int)std::floor(pos.x), (int)std::floor(pos.y), (int)std::floor(pos.z), name)) return {};
  return airLike(name) ? std::string() : name;
}

void ExternalGame::blockScanSections(const Vec3& center, int range, std::vector<BlockScanSection>& out) {
  out.clear();
  std::lock_guard<std::mutex> lock(volMtx_);
  if (!vol_.valid) return;
  auto first = [&](float at, int origin) { return activity::chunkAt(std::max(double(at) - range, double(origin))); };
  auto last = [&](float at, int origin, int size) { return activity::chunkAt(std::min(double(at) + range, double(origin) + size - 1)); };
  int maxX = last(center.x, vol_.ox, vol_.sx), maxY = last(center.y, vol_.oy, vol_.sy), maxZ = last(center.z, vol_.oz, vol_.sz);
  int minX = first(center.x, vol_.ox), minY = first(center.y, vol_.oy), minZ = first(center.z, vol_.oz);
  for (int x = minX; x <= maxX; ++x)
    for (int z = minZ; z <= maxZ; ++z)
      for (int y = minY; y <= maxY; ++y) out.push_back({{x, z}, y});
}

void ExternalGame::scanBlockSection(BlockScanSection section, const BlockScanTargets& targets, std::vector<Vec3>& out) {
  out.clear();
  std::lock_guard<std::mutex> lock(volMtx_);
  if (!vol_.valid) return;
  std::vector<bool> matches(vol_.palette.size());
  for (size_t i = 0; i < matches.size(); ++i) matches[i] = targets.count(vol_.palette[i]) != 0;
  int x0 = section.chunk.x * 16, y0 = section.y * 16, z0 = section.chunk.z * 16;
  for (int64_t y = std::max(y0, vol_.oy); y < std::min<int64_t>(y0 + 16, int64_t(vol_.oy) + vol_.sy); ++y)
    for (int64_t z = std::max(z0, vol_.oz); z < std::min<int64_t>(z0 + 16, int64_t(vol_.oz) + vol_.sz); ++z)
      for (int64_t x = std::max(x0, vol_.ox); x < std::min<int64_t>(x0 + 16, int64_t(vol_.ox) + vol_.sx); ++x) {
        size_t cell = (size_t(y - vol_.oy) * vol_.sz + size_t(z - vol_.oz)) * vol_.sx + size_t(x - vol_.ox);
        uint8_t index = vol_.cells[cell];
        if (index < matches.size() && matches[index]) out.emplace_back(float(x), float(y), float(z));
      }
}

bool ExternalGame::blockScanBox(const Vec3& cell, const BlockScanTargets& targets, Box3& box, uint32_t& color) {
  std::string name;
  if (volumeNameAt(int(cell.x), int(cell.y), int(cell.z), name) == -2 || airLike(name)) return false;
  auto it = targets.find(name);
  if (it == targets.end()) return false;
  color = it->second;
  box = {cell, cell + Vec3(1, 1, 1)};
  return true;
}

int ExternalGame::blockIndexAt(const Vec3& pos, const std::vector<std::string>& names) {
  std::string name;
  if (!knownName((int)std::floor(pos.x), (int)std::floor(pos.y), (int)std::floor(pos.z), name)) return -2;
  if (airLike(name)) return -1;
  for (size_t i = 0; i < names.size(); i++)
    if (name == names[i]) return (int)i;
  return -1;
}

int ExternalGame::anchorChargeAt(const Vec3& pos) {
  // charges live in the block state, not the name the volume carries: they come
  // from agent block replies, re-queried every 100 ms while someone asks (and
  // right after we click the anchor, see touchBlock)
  int bx = (int)std::floor(pos.x), by = (int)std::floor(pos.y), bz = (int)std::floor(pos.z);
  std::string name;
  if (!knownName(bx, by, bz, name) || name.find("respawn_anchor") == std::string::npos) return -1;
  queryBlockAsync(bx, by, bz, 100);
  std::lock_guard<std::mutex> lk(qMtx_);
  auto it = blockQueries_.find(std::make_tuple(bx, by, bz));
  return it != blockQueries_.end() && it->second.answered ? it->second.charges : -1;
}

int ExternalGame::destroyStage() {
  // The game's getDestroyStage(): progress > 0 ? (int)(progress * 10) : -1.
  float p = destroyProgress_.load();
  return p > 0.f ? (int)(p * 10.f) : -1;
}

uint64_t ExternalGame::crosshairEntity() {
  int id = crosshairId_.load();
  return id ? (uint64_t)id : 0;
}

int ExternalGame::pingMs() {
  if (!connected()) return 0;
  uint64_t now = nowMs();
  uint64_t sent = pingSentAtMs_.load();
  if (now - sent > 1000) {
    pingSentAtMs_.store(now);
    pingRttMs_.store(0);
    sendCmd("ping");
  }
  int rtt = pingRttMs_.load();
  if (rtt && now - pingSentAtMs_.load() > 5000) return 0; // stale
  return rtt;
}

} // namespace grinch::ext
