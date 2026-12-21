// Native activity modules. Drawing uses Grinch's shared palette and DrawList only.
#include "modules/activity_analysis.h"
#include "core/branding.h"
#include "modules/helpers.h"
#include <condition_variable>
#include <mutex>
#include <thread>

namespace grinch {
namespace {
namespace a = activity;
using bh::hudbox::place;
using bh::w2s;

float number(Module& m, const char* id, float fallback, float low, float high) {
  auto* value = m.find(id);
  return value && std::isfinite(value->f) ? std::clamp(value->f, low, high) : fallback;
}
uint32_t opacity(uint32_t c, unsigned alpha) { return (c & 0x00ffffffu) | (std::min(alpha, 255u) << 24); }
uint32_t accent(Module& m, const char* theme, const char* color) {
  return m.bval(theme) ? theme::hueColor(bh::guiHue()) : opacity(m.cval(color), 255);
}
Vec3 vec(a::Position p) { return {float(p.x), float(p.y), float(p.z)}; }
a::Position pos(Vec3 p) { return {p.x, p.y, p.z}; }
std::string coordinates(a::Position p) { char text[96]; snprintf(text, sizeof(text), "X %.0f  Z %.0f", p.x, p.z); return text; }
void notify(Game& game, const std::string& text, uint32_t color, bool chat, bool popup, bool sound) {
  bool written = chat && game.localMessage(std::string("[") + branding::name + "] " + text);
  if (popup || (chat && !written)) client().notify(text, color, 5.f);
  if (sound) MessageBeep(MB_ICONASTERISK);
}
Vec2 card(Module& m, const GameSnapshot& s, DrawList& dl, uint32_t color,
  const std::string& title, float width, float height, float defaultY) {
  Vec2 p = place(m, s, width, height, 16, defaultY);
  dl.rectFilled(p, p + Vec2(width, height), opacity(theme::BG0, 235), 7);
  dl.rectOutline(p, p + Vec2(width, height), opacity(color, 100), 1, 7);
  dl.rectFilled(p + Vec2(9, 11), p + Vec2(12, 27), color, 1.5f);
  dl.text(p + Vec2(20, 10), title, theme::TEXT, 14);
  return p;
}
void label(DrawList& dl, Vec2 at, const std::string& text, uint32_t color, float size = 12) {
  Vec2 extent = dl.textSize(text, size);
  Vec2 p(at.x - extent.x * .5f, at.y - extent.y - 5);
  dl.rectFilled(p - Vec2(5, 3), p + extent + Vec2(5, 3), opacity(theme::BG0, 220), 3);
  dl.text(p, text, color, size);
}
void worldLine(DrawList& dl, const GameSnapshot& s, a::Position from, a::Position to, uint32_t color, float width = 1) {
  Vec2 p, q;
  if (w2s(s, vec(from), p) && w2s(s, vec(to), q) && std::isfinite(p.x) && std::isfinite(q.x) && std::isfinite(p.y) && std::isfinite(q.y) && std::abs(p.x) < 100000 && std::abs(q.x) < 100000 && std::abs(p.y) < 100000 && std::abs(q.y) < 100000)
    dl.line(p, q, color, width);
}
void tile(DrawList& dl, const GameSnapshot& s, a::Chunk c, double height, uint32_t color, bool box, bool bright) {
  if (!a::validChunk(c)) return;
  a::Position corners[4] = {{c.x * 16.0, height, c.z * 16.0}, {c.x * 16.0, height, c.z * 16.0 + 16},
    {c.x * 16.0 + 16, height, c.z * 16.0 + 16}, {c.x * 16.0 + 16, height, c.z * 16.0}};
  Vec2 p[4]; bool projected = true;
  for (int i = 0; i < 4; ++i) projected &= w2s(s, vec(corners[i]), p[i]) && std::isfinite(p[i].x) && std::isfinite(p[i].y) && std::abs(p[i].x) < 100000 && std::abs(p[i].y) < 100000;
  if (projected && dl.triangleFilled) {
    dl.triangleFilled(p[0], p[1], p[2], opacity(color, bright ? 75 : 22));
    dl.triangleFilled(p[0], p[2], p[3], opacity(color, bright ? 75 : 22));
  }
  for (int i = 0; i < 4; ++i) {
    worldLine(dl, s, corners[i], corners[(i + 1) % 4], opacity(color, bright ? 240 : 105), bright ? 1.7f : 1.f);
    if (box) {
      auto upper = corners[i]; upper.y += 16;
      auto next = corners[(i + 1) % 4]; next.y += 16;
      worldLine(dl, s, corners[i], upper, opacity(color, 110));
      worldLine(dl, s, upper, next, opacity(color, 130));
    }
  }
}
void circle(DrawList& dl, const GameSnapshot& s, a::Position center, double radius, uint32_t color) {
  a::Position old{center.x + radius, center.y, center.z};
  for (int i = 1; i <= 64; ++i) {
    double angle = i * 6.283185307179586 / 64;
    a::Position next{center.x + std::cos(angle) * radius, center.y, center.z + std::sin(angle) * radius};
    worldLine(dl, s, old, next, color); old = next;
  }
}

class PrimeBehavior final : public Behavior {
  a::PrimeFinder finder_;
  uint64_t world_ = ~uint64_t(0), lastAlert_ = 0, eventCursor_ = 0;
  size_t cursor_ = 0;
  std::vector<a::Chunk> loaded_;
  std::string status_ = "Waiting for world data";
  bool warned_ = false;
public:
  void onEnable(Module&) override { finder_.reset(); world_ = ~uint64_t(0); cursor_ = 0; lastAlert_ = eventCursor_ = 0; warned_ = false; status_ = "Waiting for world data"; }
  void onDisable(Module& m) override {
    finder_.reset(); loaded_.clear(); m.hudW = m.hudH = 0;
    if (auto* game = client().game()) game->activityObserver(client().mm().isModuleEnabled("player-bypass"));
  }
  void frame(Module& m, Game& game, const GameSnapshot& s) override {
    if (m.enabled && !s.inGame && world_ != ~uint64_t(0)) { game.activityObserver(false); finder_.reset(); loaded_.clear(); world_ = ~uint64_t(0); status_ = "Waiting for a world"; }
  }
  void tick(Module& m, Game& game, const GameSnapshot& s) override {
    if (!s.inGame) return;
    game.activityObserver(true);
    auto caps = game.activityCapabilities();
    if (!(caps & a::LoadedChunks) || !(caps & (a::BlockLight | a::RedstoneStates))) {
      status_ = "Internal chunk data unavailable";
      if (!warned_) { client().notify("Prime Chunk Finder needs internal chunk/light data", theme::ORANGE); warned_ = true; }
      return;
    }
    uint64_t world = game.activityWorld();
    auto sections = game.primeSections();
    if (world != world_) { finder_.reset(world, sections); world_ = world; cursor_ = 0; loaded_.clear(); lastAlert_ = 0; }
    std::vector<a::Chunk> next;
    if (!game.loadedActivityChunks(next)) { status_ = "Waiting for loaded chunks"; return; }
    finder_.retainLoaded(next); loaded_ = std::move(next);
    a::Chunk own = a::chunkOf(pos(s.self.pos));
    if (s.self.pos.y < 0 && sections.end == 0) finder_.pass(own);
    int radius = int(number(m, "prime-chunk-finder-radius", 8, 2, 16));
    std::vector<a::Chunk> inRange;
    for (auto c : loaded_) if (std::max(std::abs(c.x - own.x), std::abs(c.z - own.z)) <= radius) inRange.push_back(c);
    if (inRange.empty()) { status_ = "No loaded chunks in range"; return; }
    int budget = int(number(m, "prime-chunk-finder-budget", 4, 1, 16));
    uint64_t started = nowUs();
    static const std::vector<std::string> natural = {"amethyst_cluster", "large_amethyst_bud", "medium_amethyst_bud", "small_amethyst_bud", "budding_amethyst", "amethyst_block", "redstone_ore", "deepslate_redstone_ore"};
    auto naturalNearby = [&](a::Position at) {
      for (int x = -3; x <= 3; ++x) for (int y = -3; y <= 3; ++y) for (int z = -3; z <= 3; ++z)
        if (game.blockIndexAt(Vec3(float(at.x + x + .5), float(at.y + y + .5), float(at.z + z + .5)), natural) >= 0) return true;
      return false;
    };
    auto alert = [&](const std::optional<a::PrimeMarker>& marker) {
      if (marker && (!lastAlert_ || s.time >= lastAlert_ + 5000)) {
        lastAlert_ = s.time;
        notify(game, "Prime Chunk: " + marker->reason + "  " + coordinates(marker->position), accent(m, "prime-chunk-finder-theme", "prime-chunk-finder-color"),
          m.bval("prime-chunk-finder-chat"), m.bval("prime-chunk-finder-popup"), m.bval("prime-chunk-finder-sound"));
      }
    };
    bool live = (caps & a::IncomingPackets) != 0;
    std::vector<a::Event> events; bool gap = false;
    if (game.activityEvents(eventCursor_, events, gap)) {
      if (gap) finder_.reset(world, sections); // a lost update cannot be used as a trustworthy baseline
      for (const auto& event : events) {
        if (event.kind == a::EventKind::Reset) { finder_.reset(world, sections); continue; }
        if (event.kind == a::EventKind::ChunkLoaded) { finder_.forget(event.chunk); continue; }
        if ((event.kind == a::EventKind::Light || event.kind == a::EventKind::LightBaseline) && event.light.size() == 2048) {
          if (!sections.contains(event.section)) continue;
          a::ChunkSample sample; sample.chunk = event.chunk; sample.at = event.at; sample.world = world;
          a::SectionSample section; section.y = event.section; section.lightValid = true;
          std::copy(event.light.begin(), event.light.end(), section.light.begin()); sample.sections.push_back(std::move(section));
          alert(finder_.observe(sample, own, naturalNearby, event.kind == a::EventKind::LightBaseline));
        } else if (event.kind == a::EventKind::Blocks) {
          for (size_t i = 0; i + 4 < event.changes.size(); i += 5)
            alert(finder_.blockChange({double(event.changes[i]), double(event.changes[i + 1]), double(event.changes[i + 2])}, event.changes[i + 3], event.changes[i + 4] != 0, world, event.at, own));
        }
      }
    }
    for (int i = 0; i < budget && size_t(i) < inRange.size(); ++i) {
      auto chunk = inRange[cursor_++ % inRange.size()];
      if (live && finder_.hasBlockBaseline(chunk)) continue;
      a::ChunkSample sample;
      if (game.readActivityChunk(chunk, sample)) {
        if (live && finder_.hasBaseline(chunk)) for (auto& section : sample.sections) section.lightValid = false;
        alert(finder_.observe(sample, own, naturalNearby, live));
      }
      if (nowUs() - started >= 4000) break;
    }
    status_ = std::string(live ? "Live updates" : "Snapshot scan") + "  /  " + std::to_string(finder_.markers().size()) + " flagged";
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled || !s.inGame) return;
    uint32_t color = accent(m, "prime-chunk-finder-theme", "prime-chunk-finder-color");
    double height = number(m, "prime-chunk-finder-height", 63.02f, -64, 320);
    uint64_t retain = uint64_t(number(m, "prime-chunk-finder-retention", 30, 1, 120) * 60000);
    if (!s.onScreen) for (const auto& marker : finder_.markers()) {
      if (s.time < marker.at || s.time - marker.at > retain || std::find(loaded_.begin(), loaded_.end(), marker.chunk) == loaded_.end()) continue;
      tile(dl, s, marker.chunk, height, color, false, true);
      Vec2 target;
      if (m.bval("prime-chunk-finder-tracers") && w2s(s, Vec3(float(marker.chunk.x * 16.0 + 8), float(height), float(marker.chunk.z * 16.0 + 8)), target))
        dl.line({s.windowW * .5f, s.windowH * .5f}, target, opacity(color, 190), 1.2f);
    }
    if (m.bval("prime-chunk-finder-status") && bh::hudbox::shown(m)) {
      auto p = card(m, s, dl, color, "Prime Chunk Finder", 290, 66, 118);
      dl.text(p + Vec2(12, 38), status_, theme::TEXT_DIM, 12);
    } else m.hudW = m.hudH = 0;
  }
};

class RefinerWorker {
public:
  struct Job { uint64_t world = 0, revision = 0; int area = 0; std::vector<a::Observation> observations; };
  struct Result { uint64_t world = 0, revision = 0; int area = 0; std::optional<a::RefinedArea> fit; };
  ~RefinerWorker() { stop(); }
  void start() {
    if (thread_.joinable()) return;
    stop_ = false; cancel_ = false;
    try { thread_ = std::thread([this] {
      for (;;) {
        Job job;
        { std::unique_lock<std::mutex> lock(mutex_); cv_.wait(lock, [&] { return stop_ || queued_.has_value(); });
          if (stop_) break; job = std::move(*queued_); queued_.reset(); busy_ = true; }
        std::optional<a::RefinedArea> fit;
        try { fit = a::refineAges(std::move(job.observations), &cancel_); } catch (...) { }
        { std::lock_guard<std::mutex> lock(mutex_);
          if (!stop_) result_ = Result{job.world, job.revision, job.area, std::move(fit)};
          busy_ = false; }
      }
    }); } catch (...) { stop_ = true; cancel_ = true; }
  }
  bool running() const { return thread_.joinable(); }
  void stop() {
    { std::lock_guard<std::mutex> lock(mutex_); stop_ = true; cancel_ = true; queued_.reset(); }
    cv_.notify_all(); if (thread_.joinable()) thread_.join();
    std::lock_guard<std::mutex> lock(mutex_); result_.reset(); busy_ = false;
  }
  bool submit(Job job) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stop_ || busy_ || queued_) return false;
    queued_ = std::move(job); cv_.notify_one(); return true;
  }
  std::optional<Result> take() { std::lock_guard<std::mutex> lock(mutex_); auto result = std::move(result_); result_.reset(); return result; }
  bool busy() { std::lock_guard<std::mutex> lock(mutex_); return busy_ || queued_.has_value(); }
private:
  std::mutex mutex_; std::condition_variable cv_; std::thread thread_;
  std::atomic<bool> cancel_{false}; bool stop_ = true, busy_ = false;
  std::optional<Job> queued_; std::optional<Result> result_;
};

// Use a single footprint for the world overlay and the mini-map. The survey
// still receives all candidate cells, including ties in the interior.
struct AreaView {
  const a::Cluster& area;
  a::Position center;
  a::Chunk peak;
  bool narrowed;
  AreaView(const a::Cluster& c, const a::RefinedArea* fit)
      : area(c), center(c.center), peak(c.peak), narrowed(fit && fit->pinpointed) {
    if (narrowed) {
      peak = fit->center;
      center = {peak.x * 16.0 + 8, 64, peak.z * 16.0 + 8};
    }
  }
  template<typename Draw> void drawCells(Draw draw) const {
    if (narrowed) {
      for (int x = -1; x <= 1; ++x) for (int z = -1; z <= 1; ++z) draw(a::Chunk{peak.x + x, peak.z + z});
      return;
    }
    for (auto c : area.cells) {
      // With no spatial preference, show the search boundary and its center.
      if (area.uniform && c != peak && c.x != area.cells.front().x && c.x != area.cells.back().x &&
          c.z != area.cells.front().z && c.z != area.cells.back().z) continue;
      draw(c);
    }
  }
};

class PlayerBypassBehavior final : public Behavior {
  a::PlayerFinder finder_;
  a::MobSurvey survey_;
  RefinerWorker worker_;
  std::optional<a::RefinedArea> fit_;
  std::optional<a::Chunk> guide_;
  std::vector<a::Chunk> loaded_;
  std::vector<a::Cluster> waypoints_;
  struct Point { a::Position p; std::string text; uint64_t at; int id; };
  std::deque<Point> points_;
  std::unordered_map<int, std::pair<uint64_t, a::Position>> players_;
  std::unordered_set<int> pointIds_;
  uint64_t world_ = ~uint64_t(0), revision_ = 1, solveAt_ = 0, scanAt_ = 0, sentAt_ = 0, menuClickAt_ = 0, debugAt_ = 0, eventCursor_ = 0;
  uint64_t focusEvidenceAt_ = 0;
  a::Chunk focusPeak_;
  int focus_ = 0, rtpCount_ = 0;
  bool warned_ = false, waitingTp_ = false;
  a::Position lastSelf_, scanOrigin_;
  bool haveSelf_ = false;
  bh::KeyEdge nextKey_, surveyKey_;
  std::string status_ = "Waiting for world data";
  void clearEstimate() {
    ++revision_; fit_.reset(); guide_.reset(); solveAt_ = 0;
  }
  void clearState() {
    finder_.reset(); survey_.clear(); clearEstimate(); loaded_.clear(); waypoints_.clear(); points_.clear(); players_.clear(); pointIds_.clear();
    focus_ = 0; haveSelf_ = false; waitingTp_ = false; world_ = ~uint64_t(0);
  }
  const a::Cluster* focused() const {
    const auto& clusters = finder_.clusters();
    if (clusters.empty()) return nullptr;
    for (const auto& c : clusters) if (c.primary == focus_) return &c;
    return &clusters.front();
  }
  void pointClues(Module& m, Game& game, const GameSnapshot& s) {
    if (!m.bval("player-bypass-point-clues")) { points_.clear(); return; }
    std::vector<a::Event> events; bool gap = false;
    if (game.activityEvents(eventCursor_, events, gap)) {
      if (gap) points_.clear();
      for (const auto& event : events) {
        if (event.kind != a::EventKind::Point && event.kind != a::EventKind::EntityPoint) continue;
        a::Position at = event.position; std::string detail = event.detail;
        if (event.kind == a::EventKind::EntityPoint) {
          if (event.auxiliary == s.self.id) continue;
          auto entity = std::find_if(s.entities.begin(), s.entities.end(), [&](const auto& e) { return e.id == event.auxiliary && e.kind == EntKind::Player && !e.dead; });
          if (entity == s.entities.end()) continue;
          at = pos(entity->pos); detail += " / " + entity->name;
        } else if (event.auxiliary && event.auxiliary == s.self.id && contains(detail, "Projectile")) continue;
        if (!a::valid(at)) continue;
        auto same = std::find_if(points_.begin(), points_.end(), [&](const auto& p) { return p.text == detail && a::distanceXZ(p.p, at) < 1.5 && std::abs(p.p.y - at.y) < 2; });
        if (same != points_.end()) points_.erase(same);
        points_.push_back({at, std::move(detail), event.at, event.auxiliary});
        if (points_.size() > 256) points_.pop_front();
      }
    }
    bool live = (game.activityCapabilities() & a::IncomingPackets) != 0;
    for (const auto& e : s.entities) {
      if (e.dead || !a::valid(pos(e.pos))) continue;
      if (e.kind == EntKind::Player && bh::isEnemyOf(s, e, true)) {
        auto found = players_.find(e.id);
        if (found == players_.end()) { players_[e.id] = {s.time, pos(e.pos)}; continue; }
        if (a::distanceXZ(found->second.second, pos(e.pos)) > 4) found->second = {s.time, pos(e.pos)};
        if (s.time >= found->second.first && s.time - found->second.first >= 1500 && pointIds_.insert(e.id).second)
          points_.push_back({pos(e.pos), e.name + " (received player)", s.time, e.id});
      } else if (!live && (e.kind == EntKind::Projectile || e.kind == EntKind::Fireball) && pointIds_.insert(e.id).second) {
        points_.push_back({pos(e.pos), "Projectile (owner unconfirmed)", s.time, e.id});
      }
    }
    while (points_.size() > 256) points_.pop_front();
    if (pointIds_.size() > 8192) pointIds_.clear();
    if (players_.size() > 128) players_.clear();
    uint64_t memory = uint64_t(number(m, "player-bypass-memory", 15, 1, 120) * 60000);
    while (!points_.empty() && s.time >= points_.front().at && s.time - points_.front().at > memory) points_.pop_front();
  }
  void autoTeleport(Module& m, Game& game, const GameSnapshot& s) {
    if (!m.bval("player-bypass-auto-tp")) { waitingTp_ = false; return; }
    int max = int(number(m, "player-bypass-max-rtps", 10, 0, 500));
    if (client().gameplayPaused() || !s.windowFocused) return;
    if (waitingTp_ && s.onScreen && s.openContainerId >= 0) {
      std::string wanted = lower(trim(m.sval("player-bypass-menu-item")));
      if (!wanted.empty() && s.time >= menuClickAt_ && s.time - menuClickAt_ >= 1000) {
        for (size_t i = 0; i < s.containerSlots.size() && int(i) < s.openContainerSize - 36; ++i)
          if (!s.containerSlots[i].empty && contains(lower(s.containerSlots[i].display), wanted)) { game.clickSlot(int(i), 0, "PICKUP"); menuClickAt_ = s.time; break; }
      }
    }
    uint64_t timeout = uint64_t(number(m, "player-bypass-tp-timeout", 8, 2, 30) * 1000);
    if (waitingTp_ && s.time >= sentAt_ && s.time - sentAt_ < timeout) return;
    waitingTp_ = false;
    if (max && rtpCount_ >= max) { status_ = "Auto TP limit reached"; return; }
    if (s.onScreen || finder_.warming() || finder_.clueCount() || !scanAt_ || s.time < scanAt_) return;
    uint64_t delay = uint64_t(number(m, "player-bypass-tp-delay", 3, 1, 30) * 1000);
    if (s.time - scanAt_ < 15000 + delay || (sentAt_ && s.time - sentAt_ < std::max<uint64_t>(10000, timeout))) return;
    std::string command = trim(m.sval("player-bypass-tp-command"));
    if (command.size() < 2 || command.size() > 128 || command.front() != '/' || command.find_first_of("\r\n") != std::string::npos) {
      status_ = "Auto TP needs one valid slash command"; return;
    }
    game.sendChat(command); sentAt_ = s.time; waitingTp_ = true; ++rtpCount_; status_ = "Waiting for teleport";
  }
public:
  void onEnable(Module&) override { clearState(); warned_ = false; rtpCount_ = 0; scanAt_ = sentAt_ = menuClickAt_ = debugAt_ = eventCursor_ = 0; nextKey_ = {}; surveyKey_ = {}; worker_.start(); status_ = "Waiting for world data"; }
  void onDisable(Module& m) override {
    worker_.stop(); clearState(); m.hudW = m.hudH = 0;
    if (auto* game = client().game()) game->activityObserver(client().mm().isModuleEnabled("prime-chunk-finder"));
  }
  void frame(Module& m, Game& game, const GameSnapshot& s) override {
    if (m.enabled && !s.inGame && world_ != ~uint64_t(0)) { game.activityObserver(false); clearState(); status_ = "Waiting for a world"; }
  }
  void tick(Module& m, Game& game, const GameSnapshot& s) override {
    if (!s.inGame) return;
    game.activityObserver(true);
    if (!(game.activityCapabilities() & a::LoadedChunks)) {
      status_ = "Internal chunk data unavailable";
      if (!warned_) { client().notify("Player Bypass needs internal world observations", theme::ORANGE); warned_ = true; }
      return;
    }
    uint64_t world = game.activityWorld();
    if (world_ != world) { clearState(); world_ = world; finder_.reset(world); scanAt_ = s.time; scanOrigin_ = pos(s.self.pos); }
    if (!game.loadedActivityChunks(loaded_)) { status_ = "Waiting for loaded chunks"; return; }
    a::Position self = pos(s.self.pos);
    const bool teleported = haveSelf_ && a::distanceXZ(lastSelf_, self) >= (waitingTp_ ? 64 : 256);
    if (teleported) {
      finder_.reset(world); survey_.clear(); clearEstimate(); points_.clear(); players_.clear(); pointIds_.clear();
      focus_ = 0; waitingTp_ = false; scanAt_ = s.time; scanOrigin_ = self;
    }
    lastSelf_ = self; haveSelf_ = true;
    std::vector<a::EntitySample> entities; std::vector<a::MobSample> mobs;
    for (const auto& e : s.entities) {
      if (e.dead || !a::valid(pos(e.pos))) continue;
      bool mob = e.kind == EntKind::Hostile || e.kind == EntKind::Passive;
      bool other = e.kind == EntKind::Other && (contains(e.typeName, "minecart") || contains(e.typeName, "boat") || contains(e.typeName, "painting") || contains(e.typeName, "item_frame"));
      bool candidate = (mob || other || e.kind == EntKind::Crystal) && !contains(e.typeName, "armor_stand");
      entities.push_back({e.id, e.uuidHigh, e.uuidLow, pos(e.pos), e.typeName, e.name,
        e.kind == EntKind::Hostile, e.animal, e.baby, e.ownedPet, candidate, e.kind == EntKind::Player});
      if (mob && !e.ownedPet) mobs.push_back({e.uuidHigh, e.uuidLow, pos(e.pos)});
    }
    a::FinderSettings settings;
    settings.minAge = number(m, "player-bypass-min-age", 10, 3, 600); settings.minSigns = int(number(m, "player-bypass-min-signs", 2, 1, 10));
    settings.memoryMs = uint64_t(number(m, "player-bypass-memory", 15, 1, 120) * 60000);
    bool scanAllowed = m.bval("player-bypass-fly-mode") || a::distanceXZ(scanOrigin_, self) <= 320;
    if (scanAllowed) finder_.update(s.time, world, self, teleported || s.self.ageTicks < 100, loaded_, entities, settings);
    pointClues(m, game, s);
    auto reports = finder_.takeReports();
    for (const auto& found : reports) {
      std::string message = "Possible activity #" + std::to_string(found.number) + "  " + coordinates(found.center) + "  (~" + std::to_string(found.radius) + " chunks; unconfirmed)";
      notify(game, message, accent(m, "player-bypass-theme", "player-bypass-color"), m.bval("player-bypass-chat"), m.bval("player-bypass-popup"), m.bval("player-bypass-sound"));
      if (m.bval("player-bypass-waypoints")) { if (waypoints_.size() >= 128) waypoints_.erase(waypoints_.begin()); waypoints_.push_back(found); }
      if (m.bval("player-bypass-stop-on-find") && m.bval("player-bypass-auto-tp")) { if (auto* setting = m.find("player-bypass-auto-tp")) setting->b = false; waitingTp_ = false; client().scheduleSave(); }
      if (m.bval("player-bypass-survey") && (survey_.phase() == a::SurveyPhase::Idle || survey_.phase() == a::SurveyPhase::Complete))
        survey_.start(s.time, found.center, found.cells, {int(number(m, "player-bypass-simulation", 6, 3, 16)), uint64_t(number(m, "player-bypass-survey-away", 20, 10, 60) * 1000), 3});
    }
    const auto& clusters = finder_.clusters();
    if (nextKey_.pressed(m.kval("player-bypass-next-area")) && !clusters.empty()) {
      size_t current = 0; for (size_t i = 0; i < clusters.size(); ++i) if (clusters[i].primary == focus_) current = i;
      focus_ = clusters[(current + 1) % clusters.size()].primary; clearEstimate();
    }
    const auto* area = focused();
    if (area && (area->primary != focus_ || area->last != focusEvidenceAt_ || area->peak != focusPeak_)) {
      focus_ = area->primary; focusEvidenceAt_ = area->last; focusPeak_ = area->peak; clearEstimate();
    }
    if (!area && focus_) { focus_ = 0; clearEstimate(); survey_.clear(); }
    if (auto completed = worker_.take()) if (area && completed->world == world_ && completed->revision == revision_ && completed->area == focus_) fit_ = std::move(completed->fit);
    if (area && m.bval("player-bypass-pinpoint")) {
      if (!solveAt_ || s.time - solveAt_ >= 2000) {
        RefinerWorker::Job job; job.world = world_; job.revision = revision_; job.area = focus_;
        job.observations = finder_.refinementSamples(*area);
        if (worker_.submit(std::move(job))) solveAt_ = s.time;
      }
      if (fit_ && fit_->pinpointed) guide_.reset();
      else guide_ = a::unobservedGuide(fit_ && fit_->uniqueChunks >= 6 ? fit_->secondary : area->peak, a::chunkOf(self), finder_.visited());
    } else if (solveAt_ || fit_ || guide_) clearEstimate();
    if (surveyKey_.pressed(m.kval("player-bypass-repeat-survey")) && area && m.bval("player-bypass-survey"))
      survey_.start(s.time, area->center, area->cells, {int(number(m, "player-bypass-simulation", 6, 3, 16)), uint64_t(number(m, "player-bypass-survey-away", 20, 10, 60) * 1000), 3});
    if (m.bval("player-bypass-survey")) survey_.tick(s.time, self, mobs); else survey_.clear();
    status_ = finder_.warming() ? "Establishing entity-ID baseline" : std::to_string(finder_.clueCount()) + " age clues  /  " + std::to_string(clusters.size()) + " possible areas";
    if (!scanAllowed) status_ = "Outside scan area / Fly Mode off";
    else autoTeleport(m, game, s);
    if (m.bval("player-bypass-debug") && (!debugAt_ || s.time - debugAt_ >= 10000)) {
      debugAt_ = s.time;
      char message[160];
      snprintf(message, sizeof(message), "[%s Player Bypass] %s; ID rate %.0f/s (%s)",
               branding::name, status_.c_str(), finder_.rate(), finder_.calibrated() ? "calibrated" : "assumed");
      game.localMessage(message);
    }
  }
  void draw2D(Module& m, const GameSnapshot& s, DrawList& dl) override {
    if (!m.enabled || !s.inGame) return;
    uint32_t color = accent(m, "player-bypass-theme", "player-bypass-color");
    double height = number(m, "player-bypass-height", 64, -64, 320);
    bool box = m.ival("player-bypass-chunk-mode") == 1;
    const auto* area = focused();
    std::optional<AreaView> focusView;
    if (area) focusView.emplace(*area, fit_ ? &*fit_ : nullptr);
    if (!s.onScreen) {
      int rendered = 0;
      for (const auto& cluster : finder_.clusters()) {
        const AreaView view = &cluster == area ? *focusView : AreaView(cluster, nullptr);
        if (a::distanceXZ(view.center, pos(s.self.pos)) > 2048) continue;
        if (m.bval("player-bypass-area") && rendered < 1024) view.drawCells([&](a::Chunk cell) {
          if (++rendered <= 1024) tile(dl, s, cell, height, color, box, cell == view.peak);
        });
        a::Position center = view.center; center.y = height;
        if (m.bval("player-bypass-beam")) { auto top = center; top.y = std::max(height + 48, double(s.self.pos.y + 48)); worldLine(dl, s, center, top, opacity(color, 200), 2); }
        Vec2 target;
        if (w2s(s, vec(center), target)) {
          if (m.bval("player-bypass-tracers")) dl.line({s.windowW * .5f, s.windowH * .5f}, target, opacity(color, 150), 1);
          if (m.bval("player-bypass-labels")) label(dl, target, "Possible activity  /  " + coordinates(center), theme::TEXT);
        }
      }
      if (m.bval("player-bypass-waypoints")) for (const auto& mark : waypoints_) {
        Vec2 p; auto center = area && area->number == mark.number ? focusView->center : mark.center; center.y = height;
        if (w2s(s, vec(center), p)) label(dl, p + Vec2(0, -20), "Find #" + std::to_string(mark.number), color);
      }
      if (m.bval("player-bypass-mark-clues")) for (const auto& point : points_) {
        Vec2 p; if (!w2s(s, vec(point.p), p)) continue;
        dl.circle(p, 4, opacity(color, 220), 16, 1.4f);
        if (m.bval("player-bypass-labels")) label(dl, p, point.text + " / " + std::to_string(s.time >= point.at ? (s.time - point.at) / 1000 : 0) + "s", theme::TEXT_DIM, 11);
      }
      if (focusView && m.bval("player-bypass-flight-circle")) {
        auto center = focusView->center; center.y = height;
        double radius = focusView->narrowed ? std::sqrt(2.0) * 24 : std::clamp((area->radius + 4) * 16.0, 64.0, 256.0);
        circle(dl, s, center, radius, opacity(color, 100));
      }
      if (m.bval("player-bypass-survey") && survey_.phase() != a::SurveyPhase::Idle) { auto center = survey_.center(); center.y = height; circle(dl, s, center, survey_.departureRadius(), opacity(color, 80)); }
      if (m.bval("player-bypass-survey") && !survey_.ranking().empty() && survey_.ranking().front().second > 0) {
        int shown = 0, best = survey_.ranking().front().second;
        for (const auto& ranked : survey_.ranking()) {
          if (ranked.second != best || ++shown > 16) break;
          tile(dl, s, ranked.first, height + .2, theme::GREEN, box, true);
        }
      }
      if (guide_ && m.bval("player-bypass-guide")) {
        a::Position target{guide_->x * 16.0 + 8, height, guide_->z * 16.0 + 8}; Vec2 p;
        if (w2s(s, vec(target), p)) { dl.circle(p, 7, color, 20, 1.6f); label(dl, p, "Observation guide", color); }
        float yaw, pitch; anglesTo(s.self.eye, vec(target), yaw, pitch);
        double angle = wrapDegrees(yaw - s.self.yaw) * .0174532925199433;
        Vec2 base(s.windowW * .5f, s.windowH * .5f), tip = base + Vec2(float(std::sin(angle) * 72), float(-std::cos(angle) * 72));
        Vec2 d = (tip - base).normalized(), left = tip - d * 10 + d.perp() * 5, right = tip - d * 10 - d.perp() * 5;
        dl.line(left, tip, color, 2); dl.line(right, tip, color, 2);
      }
    }
    if (!m.bval("player-bypass-status") || !bh::hudbox::shown(m)) { m.hudW = m.hudH = 0; return; }
    bool mini = m.bval("player-bypass-mini-map");
    float heightPx = mini ? 256.f : 130.f;
    auto p = card(m, s, dl, color, "Player Bypass", 310, heightPx, 194);
    dl.text(p + Vec2(12, 38), status_, theme::TEXT_DIM, 12);
    std::string refinement = !m.bval("player-bypass-pinpoint") ? "Age ranking disabled" : !worker_.running() ? "Age ranking unavailable" : fit_ ? ("Age ranking: " + std::to_string(fit_->progress()) + "%  /  " + std::to_string(fit_->uniqueChunks) + " chunks") : (worker_.busy() ? "Age ranking: computing" : "Age ranking: collecting observations");
    dl.text(p + Vec2(12, 58), refinement, fit_ && fit_->pinpointed ? color : theme::TEXT, 12);
    dl.text(p + Vec2(12, 78), "Estimated activity; player and Y unconfirmed", theme::TEXT_DIM, 11);
    std::string survey = m.bval("player-bypass-survey") ? survey_.status() : "Return survey disabled";
    if (survey.size() > 45) survey = survey.substr(0, 42) + "...";
    dl.text(p + Vec2(12, 99), survey, theme::TEXT_DIM, 11);
    if (mini) {
      Vec2 origin = p + Vec2(12, 126); constexpr float cell = 5.f;
      dl.rectFilled(origin, origin + Vec2(105, 105), opacity(theme::BG2, 230), 3);
      a::Chunk center = focusView ? focusView->peak : a::chunkOf(pos(s.self.pos));
      auto plot = [&](a::Chunk c, uint32_t col) {
        int x = c.x - center.x + 10, z = c.z - center.z + 10;
        if (x >= 0 && x < 21 && z >= 0 && z < 21) { auto q = origin + Vec2(x * cell, z * cell); dl.rectFilled(q + Vec2(.5f, .5f), q + Vec2(cell - .5f, cell - .5f), col, 0); }
      };
      if (focusView) focusView->drawCells([&](a::Chunk cell) { plot(cell, cell == center ? color : opacity(color, 130)); });
      if (m.bval("player-bypass-survey") && !survey_.ranking().empty() && survey_.ranking().front().second > 0)
        for (const auto& ranked : survey_.ranking()) if (ranked.second == survey_.ranking().front().second) plot(ranked.first, theme::GREEN);
      if (guide_) plot(*guide_, theme::YELLOW);
      plot(a::chunkOf(pos(s.self.pos)), theme::WHITE);
      dl.text(p + Vec2(130, 132), "CANDIDATE GRID", theme::TEXT_DIM, 10);
      dl.text(p + Vec2(130, 153), focusView ? coordinates(focusView->center) : "No candidate area", theme::TEXT, 11);
      const char* legend = focusView && focusView->narrowed ? "Narrowed to 3 x 3" :
        area && area->uniform ? "Search boundary" : "Accent  possible area";
      dl.text(p + Vec2(130, 174), legend, color, 11);
      dl.text(p + Vec2(130, 193), "White  your chunk", theme::TEXT, 11);
      dl.text(p + Vec2(130, 212), "Yellow  observe next", theme::YELLOW, 11);
      dl.text(p + Vec2(12, 237), "Survey movement is manual", theme::TEXT_DIM, 10);
    }
  }
};
} // namespace
std::unique_ptr<Behavior> makePrimeChunkFinder() { return std::make_unique<PrimeBehavior>(); }
std::unique_ptr<Behavior> makePlayerBypass() { return std::make_unique<PlayerBypassBehavior>(); }
} // namespace grinch
