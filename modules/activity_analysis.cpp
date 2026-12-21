#include "modules/activity_analysis.h"
#include <algorithm>
#include <iterator>
#include <limits>
#include <numeric>

namespace grinch::activity {
namespace {
Position blockPosition(Chunk c, int section, int index) {
  return {double(c.x) * 16 + (index & 15), double(section) * 16 + (index >> 8), double(c.z) * 16 + ((index >> 4) & 15)};
}
uint64_t elapsed(uint64_t now, uint64_t before) { return now >= before ? now - before : 0; }
int chunkDistance(Chunk a, Chunk b) { return std::max(std::abs(a.x - b.x), std::abs(a.z - b.z)); }
bool eligible(const EntitySample& e) {
  return e.candidate && !e.ownedPet && !e.player && e.id > 0 && e.id < 1500000000 && valid(e.position);
}
}

void PrimeFinder::reset(uint64_t world, SectionRange sections) {
  world_ = world; sections_ = sections; sequence_ = 0; cache_.clear(); passed_.clear(); passOrder_.clear(); markers_.clear();
}
void PrimeFinder::pass(Chunk c) {
  uint64_t k = key(c);
  if (!passed_.insert(k).second) return;
  passOrder_.push_back(k);
  while (passOrder_.size() > 8192) { passed_.erase(passOrder_.front()); passOrder_.pop_front(); }
}
void PrimeFinder::retainLoaded(const std::vector<Chunk>& loaded) {
  std::unordered_set<uint64_t> set;
  for (auto c : loaded) if (validChunk(c)) set.insert(key(c));
  for (auto it = cache_.begin(); it != cache_.end();) {
    if (!set.count(it->first)) it = cache_.erase(it); else ++it;
  }
}
std::optional<PrimeMarker> PrimeFinder::observe(const ChunkSample& sample, Chunk own,
  const std::function<bool(Position)>& natural, bool baseline) {
  if (!validChunk(sample.chunk)) return std::nullopt;
  if (sample.world != world_) reset(sample.world);
  uint64_t k = key(sample.chunk);
  bool ignore = baseline || sample.chunk == own || passed_.count(k) != 0;
  auto& cached = cache_[k];
  cached.sequence = ++sequence_;
  std::optional<PrimeMarker> detection;
  for (const auto& next : sample.sections) {
    if (!sections_.contains(next.y)) continue;
    auto previous = cached.sections.find(next.y);
    if (!ignore && previous != cached.sections.end()) {
      const auto& old = previous->second;
      if (old.blocksValid && next.blocksValid) {
        size_t a = 0, b = 0;
        while (a < old.redstone.size() || b < next.redstone.size()) {
          int ai = a < old.redstone.size() ? old.redstone[a].index : 4096;
          int bi = b < next.redstone.size() ? next.redstone[b].index : 4096;
          bool changed = ai != bi || old.redstone[a].state != next.redstone[b].state;
          int index = std::min(ai, bi);
          if (changed && index < 4096 && !detection)
            detection = PrimeMarker{sample.chunk, blockPosition(sample.chunk, next.y, index), "Redstone change", sample.at};
          if (ai <= bi) ++a;
          if (bi <= ai) ++b;
        }
      }
      if (!detection && old.lightValid && next.lightValid) {
        int checked = 0;
        for (int i = 0; i < 2048 && !detection; ++i) {
          unsigned diff = old.light[size_t(i)] ^ next.light[size_t(i)];
          if (!diff) continue;
          for (int half = 0; half < 2; ++half) {
            if (!(diff & (15u << (half * 4)))) continue;
            Position at = blockPosition(sample.chunk, next.y, i * 2 + half);
            if (++checked > 32) break; // bound expensive world lookups on a busy lighting update
            if (!natural || !natural(at)) {
              detection = PrimeMarker{sample.chunk, at, "Unnatural light", sample.at};
              break;
            }
          }
          if (checked > 32) break;
        }
      }
    }
    auto& target = cached.sections[next.y];
    target.y = next.y;
    if (next.lightValid) { target.light = next.light; target.lightValid = true; }
    if (next.blocksValid) { target.redstone = next.redstone; target.blocksValid = true; }
  }
  while (cache_.size() > cacheLimit_) {
    auto oldest = std::min_element(cache_.begin(), cache_.end(), [](const auto& a, const auto& b) { return a.second.sequence < b.second.sequence; });
    cache_.erase(oldest);
  }
  return detection ? record(*detection) : std::nullopt;
}
std::optional<PrimeMarker> PrimeFinder::record(PrimeMarker detection) {
    auto marker = std::find_if(markers_.begin(), markers_.end(), [&](const auto& m) { return m.chunk == detection.chunk; });
    bool fresh = marker == markers_.end();
    if (!fresh) markers_.erase(marker);
    markers_.push_back(detection);
    if (markers_.size() > 256) markers_.erase(markers_.begin());
    return fresh ? std::optional<PrimeMarker>(std::move(detection)) : std::nullopt;
}
std::optional<PrimeMarker> PrimeFinder::blockChange(Position at, int state, bool redstone, uint64_t world, uint64_t now, Chunk own) {
  if (!valid(at) || state < 0) return std::nullopt;
  if (world_ != world) reset(world);
  auto c = chunkOf(at); int sy = int(std::floor(at.y / 16.0));
  if (!sections_.contains(sy)) return std::nullopt;
  int index = (int(std::floor(at.y)) - sy * 16) * 256 + (int(std::floor(at.z)) - c.z * 16) * 16 + int(std::floor(at.x)) - c.x * 16;
  bool previous = false;
  auto cached = cache_.find(key(c));
  if (cached != cache_.end()) {
    auto section = cached->second.sections.find(sy);
    if (section != cached->second.sections.end() && section->second.blocksValid) {
      auto& cells = section->second.redstone;
      auto cell = std::lower_bound(cells.begin(), cells.end(), index, [](const auto& a, int i) { return a.index < i; });
      previous = cell != cells.end() && cell->index == index;
      if (redstone) {
        if (previous) cell->state = state; else cells.insert(cell, RedstoneCell{uint16_t(index), state});
      } else if (previous) cells.erase(cell);
    }
  }
  if (c == own || passed_.count(key(c)) || (!previous && !redstone)) return std::nullopt;
  return record({c, at, "Redstone change", now});
}

std::vector<int> calculateGrid(Chunk origin, int width, int height,
  const std::vector<Chunk>& signs, const std::vector<int>& weights, int radius) {
  if (!validChunk(origin) || width < 1 || height < 1 || width > 128 || height > 128 || radius < 0 || radius > 128 || signs.size() != weights.size()) return {};
  int stride = width + 1;
  std::vector<int> diff(size_t(stride) * size_t(height + 1), 0), result(size_t(width) * size_t(height));
  for (size_t i = 0; i < signs.size() && i < 8192; ++i) {
    if (!validChunk(signs[i])) continue;
    int x0 = std::max(0, signs[i].x - radius - origin.x), x1 = std::min(width - 1, signs[i].x + radius - origin.x);
    int z0 = std::max(0, signs[i].z - radius - origin.z), z1 = std::min(height - 1, signs[i].z + radius - origin.z);
    if (x0 > x1 || z0 > z1) continue;
    int w = std::max(-1000, std::min(1000, weights[i]));
    diff[size_t(x0 + z0 * stride)] += w; diff[size_t(x1 + 1 + z0 * stride)] -= w;
    diff[size_t(x0 + (z1 + 1) * stride)] -= w; diff[size_t(x1 + 1 + (z1 + 1) * stride)] += w;
  }
  for (int z = 0; z < height; ++z) for (int x = 0; x < width; ++x) {
    int idx = x + z * stride;
    if (x) diff[size_t(idx)] += diff[size_t(idx - 1)];
    if (z) diff[size_t(idx)] += diff[size_t(idx - stride)];
    if (x && z) diff[size_t(idx)] -= diff[size_t(idx - 1 - stride)];
    result[size_t(x + z * width)] = diff[size_t(idx)];
  }
  return result;
}
int filteredMaxId(std::vector<int> ids) {
  ids.erase(std::remove_if(ids.begin(), ids.end(), [](int id) { return id <= 0 || id >= 1500000000; }), ids.end());
  if (ids.empty()) return -1;
  std::sort(ids.begin(), ids.end());
  size_t at = ids.size() - 1;
  while (at >= 2 && int64_t(ids[at]) - ids[at - 1] > 2000000) --at;
  return ids[at];
}

void PlayerFinder::reset(uint64_t world) {
  world_ = world; started_ = newestAt_ = anchorAt_ = lastRebuild_ = lastUpdate_ = 0;
  landingComplete_ = reviewAt_ = windowAt_ = 0; minSigns_ = 0;
  newest_ = anchor_ = windowId_ = outlier_ = -1; rate_ = 3500; initialized_ = calibrated_ = warming_ = dirty_ = false;
  findNumber_ = 0; observer_ = {}; seen_.clear(); seenOrder_.clear(); visited_.clear(); visitedOrder_.clear();
  baselines_.clear(); recentActivity_.clear(); pending_.clear(); landing_.clear(); clues_.clear(); observations_.clear();
  reported_.clear(); clusters_.clear(); reports_.clear();
}
void PlayerFinder::stampChunks(Chunk self, bool moved, bool exclude, const std::vector<Chunk>& loaded, uint64_t now) {
  constexpr uint64_t retention = 300000;
  const int64_t id = exclude ? ignoredId : warming_ ? pendingId : newest_;
  auto stamp = [&](Chunk c) {
    if (!validChunk(c)) return;
    auto [it, inserted] = baselines_.try_emplace(key(c), Baseline{id});
    auto& entry = it->second;
    if (!inserted && entry.left && chunkDistance(c, self) <= 15) {
      if (elapsed(now, entry.left) > retention) entry.id = id;
      entry.left = 0;
    }
  };
  for (auto c : loaded) stamp(c);
  if (!moved) return;
  // Stamp the surrounding area before delayed entity/chunk snapshots can change its baseline.
  for (int x = -13; x <= 13; ++x) for (int z = -13; z <= 13; ++z) stamp({self.x + x, self.z + z});
  for (auto it = baselines_.begin(); it != baselines_.end();) {
    auto& left = it->second.left;
    if (chunkDistance(unpack(it->first), self) > 15) {
      if (!left) left = now;
      else if (elapsed(now, left) > retention) { it = baselines_.erase(it); continue; }
    }
    ++it;
  }
  if (baselines_.size() > 16384) {
    for (auto it = baselines_.begin(); it != baselines_.end() && baselines_.size() > 12000;)
      if (it->second.left) it = baselines_.erase(it); else ++it;
  }
}
void PlayerFinder::replacePending(int64_t id) {
  for (auto& entry : baselines_) if (entry.second.id == pendingId) entry.second.id = id;
}
void PlayerFinder::updateRate(uint64_t now) {
  if (newest_ < 0) return;
  if (anchor_ < 0) { anchorAt_ = windowAt_ = now; anchor_ = windowId_ = newest_; return; }
  if (elapsed(now, anchorAt_) >= 45000) {
    double next = double(newest_ - anchor_) * 1000.0 / double(now - anchorAt_);
    if (next >= 150 && next <= 12000) { rate_ = next; calibrated_ = true; }
  }
  // Keep the previous 90-second window so calibration continues across rollovers.
  if (elapsed(now, windowAt_) >= 90000) {
    if (elapsed(now, anchorAt_) >= 180000) { anchorAt_ = windowAt_; anchor_ = windowId_; }
    windowAt_ = now; windowId_ = newest_;
  }
}
void PlayerFinder::update(uint64_t now, uint64_t world, Position observer, bool freshJoin,
  const std::vector<Chunk>& loaded, const std::vector<EntitySample>& entities, FinderSettings settings) {
  if (!valid(observer)) return;
  settings.minAge = std::isfinite(settings.minAge) ? std::clamp(settings.minAge, 3.0, 600.0) : 10;
  settings.minSigns = std::clamp(settings.minSigns, 1, 10);
  settings.memoryMs = std::clamp<uint64_t>(settings.memoryMs, 60000, 7200000);
  const bool rewind = initialized_ && now < lastUpdate_;
  const bool teleported = initialized_ && world == world_ && distanceXZ(observer, observer_) >= 256;
  if (world != world_ || rewind || teleported) reset(world);
  Chunk self = chunkOf(observer);
  const bool moved = !initialized_ || self != chunkOf(observer_);
  const bool midSession = !initialized_ && !freshJoin && !teleported;
  lastUpdate_ = now; observer_ = observer;
  if (visited_.insert(key(self)).second) visitedOrder_.push_back(key(self));
  while (visitedOrder_.size() > 65536) { visited_.erase(visitedOrder_.front()); visitedOrder_.pop_front(); }
  if (!initialized_) {
    initialized_ = true; started_ = now; warming_ = !midSession || rewind;
    if (midSession) {
      std::vector<int> ids;
      for (const auto& e : entities) {
        if (e.id > 0 && seen_.insert(e.id).second) seenOrder_.push_back(e.id);
        if (eligible(e)) ids.push_back(e.id);
      }
      newest_ = filteredMaxId(ids); newestAt_ = now; updateRate(now);
    }
  }
  for (const auto& e : entities) {
    if (e.id <= 0 || e.id >= 1500000000 || !valid(e.position) || !seen_.insert(e.id).second) continue;
    seenOrder_.push_back(e.id);
    if (!e.candidate || e.player || e.ownedPet) continue;
    auto chunk = chunkOf(e.position);
    int distance = chunkDistance(chunk, self);
    observations_.push_back({e.id, chunk, now});
    if (observations_.size() > 8192) observations_.pop_front();
    if (warming_) { if (landing_.size() < 4096) landing_.push_back({e, now, distance}); continue; }
    if (newest_ < 0) { newest_ = e.id; newestAt_ = now; updateRate(now); replacePending(newest_); continue; }
    if (e.id > newest_) {
      double dt = double(elapsed(now, newestAt_)) / 1000.0;
      if (double(e.id - newest_) > 30000 * dt + 200000) {
        bool repeated = outlier_ >= 0 && std::abs(int64_t(e.id) - outlier_) <= 300000;
        outlier_ = e.id;
        if (!repeated) continue;
        anchor_ = -1; calibrated_ = false;
      }
      newest_ = e.id; newestAt_ = now; updateRate(now);
    }
    if (pending_.size() >= 4096) pending_.pop_front();
    pending_.push_back({e, now, distance});
  }
  while (seenOrder_.size() > 200000) { seen_.erase(seenOrder_.front()); seenOrder_.pop_front(); }
  stampChunks(self, moved, midSession, loaded, now);
  if (warming_ && landing_.empty() && elapsed(now, started_) >= 15000) warming_ = false;
  if (warming_ && !landing_.empty() && elapsed(now, landing_.front().at) >= 3000) {
    std::unordered_set<int> present;
    for (const auto& e : entities) if (eligible(e)) present.insert(e.id);
    std::vector<int> ids;
    for (const auto& c : landing_) if (present.count(c.entity.id)) ids.push_back(c.entity.id);
    int high = filteredMaxId(ids);
    if (high > 0) {
      newest_ = high; newestAt_ = now; updateRate(now);
      std::sort(ids.begin(), ids.end()); int low = high;
      for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
        if (*it > high) continue;
        if (int64_t(low) - *it > 20000) break;
        low = *it;
      }
      replacePending(low);
      for (const auto& c : landing_) if (c.entity.id <= high && present.count(c.entity.id)) candidate(c, now, settings);
      landingComplete_ = now;
    } else replacePending(ignoredId);
    landing_.clear(); warming_ = false;
  }
  while (!pending_.empty() && elapsed(now, pending_.front().at) >= 600) {
    candidate(pending_.front(), now, settings); pending_.pop_front();
  }
  while (!clues_.empty() && elapsed(now, clues_.front().observation.at) > settings.memoryMs) { clues_.pop_front(); dirty_ = true; }
  while (!observations_.empty() && elapsed(now, observations_.front().at) > settings.memoryMs) observations_.pop_front();
  for (auto it = recentActivity_.begin(); it != recentActivity_.end();) {
    if (elapsed(now, it->second) > settings.memoryMs) { it = recentActivity_.erase(it); dirty_ = true; } else ++it;
  }
  if (dirty_ || (reviewAt_ && now >= reviewAt_) || minSigns_ != settings.minSigns || elapsed(now, lastRebuild_) >= 1000) {
    rebuild(now, settings); dirty_ = false; lastRebuild_ = now; minSigns_ = settings.minSigns;
  }
}
void PlayerFinder::candidate(const Candidate& c, uint64_t now, const FinderSettings& settings) {
  const auto& e = c.entity;
  auto own = baselines_.find(key(chunkOf(e.position)));
  if (own == baselines_.end() || own->second.id < 0 || e.ownedPet) return;
  int64_t baseline = own->second.id;
  int radius = e.hostile ? 5 : 2;
  auto chunk = chunkOf(e.position);
  for (int x = -radius; x <= radius; ++x) for (int z = -radius; z <= radius; ++z) {
    auto it = baselines_.find(key({chunk.x + x, chunk.z + z}));
    if (it != baselines_.end() && it->second.id >= 0) baseline = std::min(baseline, it->second.id);
  }
  int64_t gap = baseline - e.id;
  double age = double(gap) / rate_;
  if (age >= settings.minAge && (calibrated_ || gap >= 100000)) {
    if (clues_.size() >= 600) clues_.pop_front();
    clues_.push_back({{e.id, chunk, now}, e.position, e.type, age, calibrated_}); dirty_ = true;
  } else if (e.id >= own->second.id) {
    landingComplete_ = now;
    if (reviewAt_) dirty_ = true;
    if (!e.animal || e.baby || c.distance < 5) return;
    if (recentActivity_.size() >= 6000) {
      auto oldest = std::min_element(recentActivity_.begin(), recentActivity_.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
      recentActivity_.erase(oldest);
    }
    recentActivity_[key(chunk)] = now; dirty_ = true;
  }
}
void PlayerFinder::rebuild(uint64_t now, const FinderSettings& settings) {
  struct Group {
    Cluster area;
    Chunk min, max;
    uint64_t earliest = UINT64_MAX;
  };
  std::vector<Group> groups;
  for (const auto& clue : clues_) {
    const auto c = clue.observation.chunk;
    auto group = std::find_if(groups.begin(), groups.end(), [&](const Group& g) {
      return std::max(g.max.x, c.x) - std::min(g.min.x, c.x) <= 20 &&
             std::max(g.max.z, c.z) - std::min(g.min.z, c.z) <= 20;
    });
    if (group == groups.end()) {
      groups.push_back({{}, c, c});
      group = std::prev(groups.end());
      group->area.primary = clue.observation.id;
      group->area.first = clue.observation.at;
    }
    group->min = {std::min(group->min.x, c.x), std::min(group->min.z, c.z)};
    group->max = {std::max(group->max.x, c.x), std::max(group->max.z, c.z)};
    group->area.clues.push_back(clue);
    group->area.last = clue.observation.at;
    group->area.peakAge = std::max(group->area.peakAge, clue.age);
    if (clue.calibrated) {
      auto ageMs = uint64_t(std::llround(clue.age * 1000));
      group->earliest = std::min(group->earliest, elapsed(clue.observation.at, ageMs));
    }
  }

  clusters_.clear();
  reviewAt_ = 0;
  reported_.erase(std::remove_if(reported_.begin(), reported_.end(), [&](const auto& r) { return elapsed(now, r.at) > settings.memoryMs; }), reported_.end());
  for (auto& group : groups) {
    auto& cluster = group.area;
    // A nearby previous report suppresses duplicate alerts, never the evidence check.
    if (int(cluster.clues.size()) < settings.minSigns && cluster.peakAge < 120) continue;
    const auto readyAt = cluster.first + (cluster.first > landingComplete_ ? 20000 : 500);
    if (now < readyAt) {
      if (!reviewAt_ || readyAt < reviewAt_) reviewAt_ = readyAt;
      continue;
    }
    Chunk origin{group.max.x - 10, group.max.z - 10}, end{group.min.x + 10, group.min.z + 10};
    int width = end.x - origin.x + 1, height = end.z - origin.z + 1;
    std::vector<Chunk> signs; std::vector<int> weights;
    for (const auto& s : recentActivity_) {
      if (group.earliest != UINT64_MAX && s.second < group.earliest) continue;
      const auto c = unpack(s.first);
      if (c.x + 8 < origin.x || c.x - 8 > end.x || c.z + 8 < origin.z || c.z - 8 > end.z) continue;
      signs.push_back(c);
      weights.push_back(elapsed(now, s.second) <= 300000 ? 2 : 1);
    }
    auto scores = calculateGrid(origin, width, height, signs, weights, 8);
    if (scores.empty()) continue;
    int low = *std::min_element(scores.begin(), scores.end());
    cluster.uniform = std::all_of(scores.begin(), scores.end(), [&](int score) { return score == low; });
    double xSum = 0, zSum = 0;
    for (int z = 0; z < height; ++z) for (int x = 0; x < width; ++x) if (scores[size_t(x + z * width)] == low) {
      cluster.cells.push_back({origin.x + x, origin.z + z}); xSum += origin.x + x + .5; zSum += origin.z + z + .5;
    }
    double xMean = xSum / cluster.cells.size(), zMean = zSum / cluster.cells.size();
    cluster.peak = {int(std::floor(xMean)), int(std::floor(zMean))};
    if (scores[size_t(cluster.peak.x - origin.x + (cluster.peak.z - origin.z) * width)] != low) {
      auto distance = [&](Chunk c) {
        double dx = c.x + .5 - xMean, dz = c.z + .5 - zMean;
        return dx * dx + dz * dz;
      };
      cluster.peak = *std::min_element(cluster.cells.begin(), cluster.cells.end(), [&](Chunk a, Chunk b) { return distance(a) < distance(b); });
      xMean = cluster.peak.x + .5; zMean = cluster.peak.z + .5;
    }
    cluster.center = {xMean * 16.0, 64, zMean * 16.0};
    for (auto c : cluster.cells) {
      double distance = std::max(std::abs(c.x + .5 - xMean), std::abs(c.z + .5 - zMean));
      cluster.radius = std::max(cluster.radius, int(std::ceil(distance)));
    }
    cluster.totalSigns = int(signs.size());
    auto report = std::find_if(reported_.begin(), reported_.end(), [&](const auto& r) { return r.primary == cluster.primary; });
    if (report == reported_.end()) {
      report = std::find_if(reported_.begin(), reported_.end(), [&](const auto& r) {
        return std::abs(r.center.x - cluster.center.x) <= 96 && std::abs(r.center.z - cluster.center.z) <= 96;
      });
    }
    if (report != reported_.end()) {
      cluster.number = report->number;
      report->at = now;
    } else {
      cluster.number = ++findNumber_;
      if (reported_.size() >= 128) reported_.erase(reported_.begin());
      reported_.push_back({cluster.center, cluster.number, cluster.primary, now});
      if (reports_.size() >= 64) reports_.erase(reports_.begin());
      reports_.push_back(cluster);
    }
    clusters_.push_back(std::move(cluster));
  }
}
std::vector<Observation> PlayerFinder::refinementSamples(const Cluster& area) const {
  std::vector<Observation> samples;
  std::vector<int> ids;
  std::unordered_set<int> seen;
  for (const auto& clue : area.clues) if (seen.insert(clue.observation.id).second) {
    samples.push_back(clue.observation);
    ids.push_back(clue.observation.id);
  }
  std::sort(ids.begin(), ids.end());
  const auto center = chunkOf(area.center);
  // Only original age clues anchor ID ranges. Nearby samples cannot extend the range.
  for (const auto& o : observations_) {
    if (chunkDistance(o.chunk, center) > 26 || seen.count(o.id)) continue;
    auto next = std::lower_bound(ids.begin(), ids.end(), o.id);
    if ((next != ids.end() && *next - o.id < 5000) || (next != ids.begin() && o.id - *std::prev(next) < 5000)) {
      samples.push_back(o);
      seen.insert(o.id);
    }
  }
  return samples;
}
std::vector<Cluster> PlayerFinder::takeReports() { auto out = std::move(reports_); reports_.clear(); return out; }

namespace {
std::vector<double> ranks(const std::vector<double>& values) {
  std::vector<size_t> order(values.size()); std::iota(order.begin(), order.end(), size_t(0));
  std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return values[a] < values[b]; });
  std::vector<double> result(values.size());
  for (size_t first = 0; first < order.size();) {
    size_t end = first + 1;
    while (end < order.size() && values[order[end]] == values[order[first]]) ++end;
    for (size_t i = first; i < end; ++i) result[order[i]] = double(first + end - 1) / 2.0;
    first = end;
  }
  return result;
}
double correlation(const std::vector<double>& b) {
  if (b.empty()) return 0;
  double am = double(b.size() - 1) / 2, bm = std::accumulate(b.begin(), b.end(), 0.0) / b.size();
  double ab = 0, aa = 0, bb = 0;
  for (size_t i = 0; i < b.size(); ++i) { double a = double(i) - am, d = b[i] - bm; ab += a * d; aa += a * a; bb += d * d; }
  return aa > 0 && bb > 0 ? ab / std::sqrt(aa * bb) : 0;
}
struct Peak { Chunk center, min, max; int radius = 0; double score = -2; bool boundary = false; };
std::optional<Peak> scoreGrid(const std::vector<Chunk>& chunks, Chunk min, Chunk max, bool euclidean, const std::atomic<bool>* cancel) {
  int width = max.x - min.x + 1, height = max.z - min.z + 1;
  if (width < 1 || height < 1 || width > 27 || height > 27) return std::nullopt;
  std::vector<double> scores(size_t(width * height)), distances(chunks.size()); Peak peak; Chunk best{};
  for (int z = min.z; z <= max.z; ++z) {
    if (cancel && cancel->load()) return std::nullopt;
    for (int x = min.x; x <= max.x; ++x) {
      for (size_t i = 0; i < chunks.size(); ++i) {
        double dx = chunks[i].x - x, dz = chunks[i].z - z;
        distances[i] = euclidean ? dx * dx + dz * dz : std::max(std::abs(dx), std::abs(dz));
      }
      double score = correlation(ranks(distances)); scores[size_t(x - min.x + (z - min.z) * width)] = score;
      if (score > peak.score) { peak.score = score; best = {x, z}; }
    }
  }
  peak.min = max; peak.max = min; double sx = 0, sz = 0; int count = 0;
  for (int z = min.z; z <= max.z; ++z) for (int x = min.x; x <= max.x; ++x) {
    if (scores[size_t(x - min.x + (z - min.z) * width)] < peak.score - .02) continue;
    sx += x; sz += z; ++count;
    peak.radius = std::max(peak.radius, std::max(std::abs(x - best.x), std::abs(z - best.z)));
    peak.min.x = std::min(peak.min.x, x); peak.min.z = std::min(peak.min.z, z); peak.max.x = std::max(peak.max.x, x); peak.max.z = std::max(peak.max.z, z);
  }
  if (!count) return std::nullopt;
  peak.center = {int(std::floor(sx / count + .5)), int(std::floor(sz / count + .5))};
  peak.boundary = best.x == min.x || best.x == max.x || best.z == min.z || best.z == max.z;
  return peak;
}
}
int RefinedArea::progress() const {
  if (pinpointed) return 100;
  if (uniqueChunks < 6 || radius < 0) return std::min(uniqueChunks, 6) * 5;
  double n = std::clamp((uniqueChunks - 6) / 4.0, 0.0, 1.0), r = std::clamp((6 - radius) / 5.0, 0.0, 1.0), c = std::clamp((correlation - .6) / .27, 0.0, 1.0);
  double value = 30 + 69 * (.5 * n + .5 * (.6 * r + .4 * c) * std::min(1.0, .3 + n));
  if (boundary || limited) value = std::min(value, 85.0);
  return int(std::clamp(std::lround(value), 0l, 99l));
}
std::optional<RefinedArea> refineAges(std::vector<Observation> input, const std::atomic<bool>* cancel) {
  input.erase(std::remove_if(input.begin(), input.end(), [](const auto& o) { return !validChunk(o.chunk) || o.id <= 0 || o.id >= 1500000000; }), input.end());
  const bool limited = input.size() > 1024;
  if (limited) {
    for (size_t i = 0; i < 1024; ++i) input[i] = input[i * input.size() / 1024];
    input.resize(1024);
  }
  std::sort(input.begin(), input.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
  std::optional<RefinedArea> result;
  for (size_t first = 0; first < input.size();) {
    if (cancel && cancel->load()) return std::nullopt;
    size_t end = first + 1;
    while (end < input.size() && int64_t(input[end].id) - input[end - 1].id < 5000) ++end;
    std::vector<Chunk> chunks; std::unordered_set<uint64_t> seen;
    for (size_t i = first; i < end; ++i) if (seen.insert(key(input[i].chunk)).second) chunks.push_back(input[i].chunk);
    RefinedArea next; next.limited = limited; next.uniqueChunks = int(chunks.size()); next.center = next.secondary = chunks.front();
    if (chunks.size() >= 6) {
      Chunk min = chunks.front(), max = min;
      for (auto c : chunks) { min.x = std::min(min.x, c.x); min.z = std::min(min.z, c.z); max.x = std::max(max.x, c.x); max.z = std::max(max.z, c.z); }
      Chunk low{max.x - 13, max.z - 13}, high{min.x + 13, min.z + 13};
      auto square = scoreGrid(chunks, low, high, false, cancel), round = scoreGrid(chunks, low, high, true, cancel);
      if (square && round) {
        next.center = square->center; next.secondary = round->center; next.correlation = square->score; next.radius = square->radius; next.boundary = square->boundary;
        next.pinpointed = chunks.size() >= 10 && next.correlation >= .87 && next.radius <= 1 && !next.boundary;
        next.min = {round->min.x - 3, round->min.z - 3}; next.max = {round->max.x + 3, round->max.z + 3};
        next.broad = !next.pinpointed && round->score >= .85 && next.max.x - next.min.x + 1 <= 13 && next.max.z - next.min.z + 1 <= 13;
        if (next.pinpointed) next.secondary = next.center;
      }
    }
    if (next.pinpointed) { next.pinpointed = !limited; return next; }
    if (!result || (next.broad && !result->broad) || (next.broad == result->broad && next.uniqueChunks > result->uniqueChunks)) result = next;
    first = end;
  }
  return result;
}
std::optional<Chunk> unobservedGuide(Chunk center, Chunk observer, const std::unordered_set<uint64_t>& visited) {
  if (!validChunk(center) || !validChunk(observer)) return std::nullopt;
  int prefix[22][22]{};
  for (int x = 0; x < 21; ++x) for (int z = 0; z < 21; ++z) {
    int missing = visited.count(key({center.x - 10 + x, center.z - 10 + z})) ? 0 : 1;
    prefix[x + 1][z + 1] = prefix[x][z + 1] + prefix[x + 1][z] - prefix[x][z] + missing;
  }
  if (prefix[21][21] < 6) return std::nullopt;
  double best = -1; std::optional<Chunk> result;
  for (int x = 0; x < 21; ++x) for (int z = 0; z < 21; ++z) {
    int x0 = std::max(0, x - 6), x1 = std::min(21, x + 7), z0 = std::max(0, z - 6), z1 = std::min(21, z + 7);
    int missing = prefix[x1][z1] - prefix[x0][z1] - prefix[x1][z0] + prefix[x0][z0];
    Chunk at{center.x - 10 + x, center.z - 10 + z};
    double score = missing / (1.0 + std::max(std::abs(at.x - observer.x), std::abs(at.z - observer.z)) / 8.0);
    if (missing && score > best) { best = score; result = at; }
  }
  return result;
}

void MobSurvey::clear() {
  phase_ = SurveyPhase::Idle; baseline_.clear(); seenAway_.clear(); compared_.clear(); moved_.clear(); cells_.clear(); checks_.clear(); ranking_.clear();
  hasPrevious_ = false; matched_ = 0; detail_ = "Waiting for a candidate area";
}
void MobSurvey::start(uint64_t now, Position center, std::vector<Chunk> cells, SurveySettings settings) {
  if (!valid(center)) return;
  settings.simulationChunks = std::clamp(settings.simulationChunks, 3, 32); settings.awayMs = std::clamp<uint64_t>(settings.awayMs, 10000, 180000);
  settings.movement = std::isfinite(settings.movement) ? std::clamp(settings.movement, 1.0, 16.0) : 3;
  bool same = phase_ != SurveyPhase::Idle && distanceXZ(center, center_) <= 16 && settings_.simulationChunks == settings.simulationChunks && settings_.awayMs == settings.awayMs;
  if (!same) clear();
  center_ = center; settings_ = settings;
  if (!same || cells_.empty()) {
    std::unordered_set<uint64_t> seen; cells_.clear();
    for (auto c : cells) if (validChunk(c) && cells_.size() < 1024 && seen.insert(key(c)).second) cells_.push_back(c);
    if (cells_.empty()) { auto c = chunkOf(center); for (int x = -3; x <= 3; ++x) for (int z = -3; z <= 3; ++z) cells_.push_back({c.x + x, c.z + z}); }
  }
  departure_ = std::sqrt(2.0) * (48 + (settings.simulationChunks + 3) * 16.0);
  baseline_.clear(); seenAway_.clear(); compared_.clear(); moved_.clear(); matched_ = 0; outsideAt_ = returnedAt_ = 0;
  started_ = lastTick_ = now; hasPrevious_ = false; phase_ = SurveyPhase::Baseline; detail_ = "Sampling nearby mobs for 3 seconds";
}
void MobSurvey::tick(uint64_t now, Position observer, const std::vector<MobSample>& received) {
  if (phase_ == SurveyPhase::Idle || phase_ == SurveyPhase::Complete) return;
  if (!valid(observer) || now < lastTick_ || elapsed(now, lastTick_) > 15000 || elapsed(now, started_) > 900000 || (hasPrevious_ && distanceXZ(observer, previous_) > 96)) {
    phase_ = SurveyPhase::Complete; detail_ = "Survey stopped after teleport, timeout or invalid data"; return;
  }
  previous_ = observer; hasPrevious_ = true; lastTick_ = now;
  std::map<Id, Position> observed;
  for (const auto& s : received) if (observed.size() < 128 && (s.high || s.low) && valid(s.position)) observed.emplace(Id{s.high, s.low}, s.position);
  double distance = distanceXZ(observer, center_);
  if (phase_ == SurveyPhase::Baseline) {
    for (const auto& s : observed) if ((baseline_.size() < 128 || baseline_.count(s.first)) && distanceXZ(s.second, center_) <= 48) baseline_[s.first] = s.second;
    if (elapsed(now, started_) >= 3000 && baseline_.size() >= 2) { phase_ = SurveyPhase::Leave; detail_ = "Leave the assumed simulation-range circle"; }
    else if (elapsed(now, started_) >= 30000) { phase_ = SurveyPhase::Complete; detail_ = "Inconclusive: need more nearby mobs"; }
  } else if (phase_ == SurveyPhase::Leave) {
    for (const auto& s : observed) if (baseline_.count(s.first)) baseline_[s.first] = s.second;
    for (auto it = baseline_.begin(); it != baseline_.end();) if (distanceXZ(it->second, center_) > 48) it = baseline_.erase(it); else ++it;
    if (distance > departure_) { outsideAt_ = now; phase_ = SurveyPhase::Wait; seenAway_.clear(); detail_ = "Remain outside the assumed range"; }
  } else if (phase_ == SurveyPhase::Wait) {
    if (distance <= departure_) { phase_ = SurveyPhase::Leave; outsideAt_ = 0; seenAway_.clear(); detail_ = "Wait interrupted; leave the circle again"; }
    else if (elapsed(now, outsideAt_) >= settings_.awayMs) { phase_ = SurveyPhase::Return; detail_ = "Return to the centre to compare received mobs"; }
    else detail_ = "Wait outside for " + std::to_string((settings_.awayMs - elapsed(now, outsideAt_) + 999) / 1000) + "s";
  } else if (phase_ == SurveyPhase::Return) {
    for (const auto& s : observed) {
      auto old = baseline_.find(s.first);
      if (old == baseline_.end() || seenAway_.count(s.first) || compared_.count(s.first)) continue;
      compared_[s.first] = true;
      double delta = std::sqrt(std::pow(s.second.x - old->second.x, 2) + std::pow(s.second.y - old->second.y, 2) + std::pow(s.second.z - old->second.z, 2));
      if (delta > 64) continue;
      ++matched_; if (!returnedAt_) returnedAt_ = now;
      if (delta >= settings_.movement) moved_.push_back(old->second);
    }
    if (!returnedAt_ && distance <= 48) returnedAt_ = now;
    if (returnedAt_ && elapsed(now, returnedAt_) >= 10000) finish();
  }
  if (phase_ == SurveyPhase::Wait) for (const auto& s : observed) if (baseline_.count(s.first)) seenAway_[s.first] = true;
}
void MobSurvey::finish() {
  std::vector<Chunk> supported;
  if (matched_ >= 2) for (auto cell : cells_) {
    int near = 0;
    for (auto p : moved_) { auto c = chunkOf(p); if (std::abs(c.x - cell.x) <= settings_.simulationChunks && std::abs(c.z - cell.z) <= settings_.simulationChunks) ++near; }
    if (near >= 2) supported.push_back(cell);
  }
  checks_.push_back(std::move(supported)); if (checks_.size() > 16) checks_.pop_front();
  std::unordered_map<uint64_t, int> totals;
  for (const auto& check : checks_) for (auto c : check) ++totals[key(c)];
  ranking_.clear();
  for (auto c : cells_) ranking_.push_back({c, totals[key(c)]});
  std::sort(ranking_.begin(), ranking_.end(), [&](const auto& a, const auto& b) {
    if (a.second != b.second) return a.second > b.second;
    return std::hypot(a.first.x * 16.0 + 8 - center_.x, a.first.z * 16.0 + 8 - center_.z) < std::hypot(b.first.x * 16.0 + 8 - center_.x, b.first.z * 16.0 + 8 - center_.z);
  });
  phase_ = SurveyPhase::Complete;
  detail_ = matched_ < 2 ? "Inconclusive: need more matching mobs" : std::to_string(moved_.size()) + "/" + std::to_string(matched_) + " moved across the observation gap";
}
} // namespace grinch::activity
