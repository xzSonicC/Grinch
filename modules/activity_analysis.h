// C++17 port of the supplied KuroPlus activity heuristics. No game or renderer dependencies.
#pragma once
#include "core/activity_data.h"
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace grinch::activity {
struct PrimeMarker { Chunk chunk; Position position; std::string reason; uint64_t at = 0; };
class PrimeFinder {
public:
  explicit PrimeFinder(size_t cacheLimit = 2000) : cacheLimit_(cacheLimit ? cacheLimit : 1) {}
  void reset(uint64_t world = 0, SectionRange sections = {});
  void pass(Chunk c);
  void retainLoaded(const std::vector<Chunk>& loaded);
  void forget(Chunk c) { cache_.erase(key(c)); }
  bool hasBaseline(Chunk c) const { return cache_.count(key(c)) != 0; }
  bool hasBlockBaseline(Chunk c) const {
    auto it = cache_.find(key(c)); if (it == cache_.end()) return false;
    for (const auto& section : it->second.sections) if (!section.second.blocksValid) return false;
    return true;
  }
  std::optional<PrimeMarker> observe(const ChunkSample&, Chunk own, const std::function<bool(Position)>& natural, bool baseline = false);
  std::optional<PrimeMarker> blockChange(Position at, int state, bool redstone, uint64_t world, uint64_t now, Chunk own);
  const std::vector<PrimeMarker>& markers() const { return markers_; }
  size_t cacheSize() const { return cache_.size(); }
private:
  struct Cached { std::map<int, SectionSample> sections; uint64_t sequence = 0; };
  uint64_t world_ = 0, sequence_ = 0;
  SectionRange sections_;
  size_t cacheLimit_;
  std::unordered_map<uint64_t, Cached> cache_;
  std::unordered_set<uint64_t> passed_;
  std::deque<uint64_t> passOrder_;
  std::vector<PrimeMarker> markers_;
  std::optional<PrimeMarker> record(PrimeMarker marker);
};

struct Observation { int id = 0; Chunk chunk; uint64_t at = 0; };
struct EntitySample {
  int id = 0;
  uint64_t uuidHigh = 0, uuidLow = 0;
  Position position;
  std::string type, name;
  bool hostile = false, animal = false, baby = false, ownedPet = false, candidate = true, player = false;
};
struct FinderSettings { double minAge = 10; int minSigns = 2; uint64_t memoryMs = 900000; };
struct Clue { Observation observation; Position position; std::string type; double age = 0; bool calibrated = false; };
struct Cluster {
  int primary = 0, number = 0;
  std::vector<Clue> clues;
  std::vector<Chunk> cells;
  Position center;
  Chunk peak;
  int radius = 2, totalSigns = 0;
  bool uniform = false;
  uint64_t first = 0, last = 0;
  double peakAge = 0;
};
std::vector<int> calculateGrid(Chunk origin, int width, int height,
  const std::vector<Chunk>& signs, const std::vector<int>& weights, int radius);
int filteredMaxId(std::vector<int> ids);

class PlayerFinder {
public:
  void reset(uint64_t world = 0);
  void update(uint64_t now, uint64_t world, Position observer, bool freshJoin,
    const std::vector<Chunk>& loaded, const std::vector<EntitySample>& entities, FinderSettings settings);
  // Only areas that have qualified for a report may be displayed or refined.
  const std::vector<Cluster>& clusters() const { return clusters_; }
  std::vector<Observation> refinementSamples(const Cluster&) const;
  const std::unordered_set<uint64_t>& visited() const { return visited_; }
  std::vector<Cluster> takeReports();
  double rate() const { return rate_; }
  bool calibrated() const { return calibrated_; }
  bool warming() const { return warming_; }
  size_t clueCount() const { return clues_.size(); }
private:
  struct Candidate { EntitySample entity; uint64_t at; int distance; };
  static constexpr int64_t pendingId = -1, ignoredId = -2;
  struct Baseline { int64_t id; uint64_t left = 0; };
  uint64_t world_ = 0, started_ = 0, newestAt_ = 0, anchorAt_ = 0, lastRebuild_ = 0, lastUpdate_ = 0;
  uint64_t landingComplete_ = 0, reviewAt_ = 0, windowAt_ = 0;
  int minSigns_ = 0;
  int64_t newest_ = -1, anchor_ = -1, windowId_ = -1, outlier_ = -1;
  double rate_ = 3500;
  bool initialized_ = false, calibrated_ = false, warming_ = false, dirty_ = false;
  int findNumber_ = 0;
  Position observer_;
  std::unordered_set<int> seen_;
  std::deque<int> seenOrder_;
  std::unordered_set<uint64_t> visited_;
  std::deque<uint64_t> visitedOrder_;
  std::unordered_map<uint64_t, Baseline> baselines_;
  std::unordered_map<uint64_t, uint64_t> recentActivity_;
  std::deque<Candidate> pending_, landing_;
  std::deque<Clue> clues_;
  std::deque<Observation> observations_;
  struct Report { Position center; int number, primary; uint64_t at; };
  std::vector<Report> reported_;
  std::vector<Cluster> clusters_, reports_;
  void updateRate(uint64_t now);
  void stampChunks(Chunk, bool, bool, const std::vector<Chunk>&, uint64_t);
  void replacePending(int64_t id);
  void candidate(const Candidate&, uint64_t, const FinderSettings&);
  void rebuild(uint64_t, const FinderSettings&);
};

struct RefinedArea {
  Chunk center, secondary, min, max;
  double correlation = 0;
  int radius = -1, uniqueChunks = 0;
  bool boundary = false, pinpointed = false, broad = false, limited = false;
  int progress() const;
};
std::optional<RefinedArea> refineAges(std::vector<Observation>, const std::atomic<bool>* cancel = nullptr);
std::optional<Chunk> unobservedGuide(Chunk center, Chunk observer, const std::unordered_set<uint64_t>& visited);

struct MobSample { uint64_t high = 0, low = 0; Position position; };
enum class SurveyPhase { Idle, Baseline, Leave, Wait, Return, Complete };
struct SurveySettings { int simulationChunks = 6; uint64_t awayMs = 20000; double movement = 3; };
class MobSurvey {
public:
  void clear();
  void start(uint64_t now, Position center, std::vector<Chunk> cells, SurveySettings);
  void tick(uint64_t now, Position observer, const std::vector<MobSample>&);
  SurveyPhase phase() const { return phase_; }
  const std::string& status() const { return detail_; }
  Position center() const { return center_; }
  double departureRadius() const { return departure_; }
  const std::vector<std::pair<Chunk, int>>& ranking() const { return ranking_; }
  int matched() const { return matched_; }
  int moved() const { return int(moved_.size()); }
private:
  using Id = std::pair<uint64_t, uint64_t>;
  SurveyPhase phase_ = SurveyPhase::Idle;
  SurveySettings settings_;
  Position center_, previous_;
  bool hasPrevious_ = false;
  uint64_t started_ = 0, lastTick_ = 0, outsideAt_ = 0, returnedAt_ = 0;
  double departure_ = 0;
  int matched_ = 0;
  std::map<Id, Position> baseline_;
  std::map<Id, bool> seenAway_, compared_;
  std::vector<Position> moved_;
  std::vector<Chunk> cells_;
  std::deque<std::vector<Chunk>> checks_;
  std::vector<std::pair<Chunk, int>> ranking_;
  std::string detail_ = "Waiting for a candidate area";
  void finish();
};
} // namespace grinch::activity
