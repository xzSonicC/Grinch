#include "modules/activity_analysis.h"
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>

using namespace grinch::activity;
static int checks = 0;
static void check(bool success, const char* message) { ++checks; if (!success) throw std::runtime_error(message); }

static void chunksAndGrid() {
  std::array<uint32_t, 4096> decoded{};
  check(decodePalette({}, 0, decoded) && decoded[4095] == 0, "uniform palette storage");
  check(!decodePalette({}, 5, decoded) && !decodePalette({}, 65, decoded), "reject truncated and invalid packed storage");
  for (int bits : {1, 4, 5, 9, 15, 32}) {
    int per = 64 / bits; std::vector<uint64_t> packed(size_t((4096 + per - 1) / per), 0);
    uint64_t mask = (uint64_t(1) << bits) - 1;
    for (int i = 0; i < 4096; ++i) packed[size_t(i / per)] |= (uint64_t(i * 37) & mask) << ((i % per) * bits);
    check(decodePalette(packed, bits, decoded), "decode palette storage with padded long boundaries");
    for (int i = 0; i < 4096; ++i) check(decoded[size_t(i)] == ((uint64_t(i * 37)) & mask), "preserve global and local palette indices");
  }
  check(chunkAt(-.01) == -1 && chunkAt(-16) == -1 && chunkAt(-16.01) == -2, "negative chunk flooring");
  for (auto c : std::vector<Chunk>{{-1875000, 1875000}, {-1, -2}, {0, 0}, {1234, -5678}}) check(unpack(key(c)) == c, "signed chunk key round-trip");
  check(!valid({std::numeric_limits<double>::quiet_NaN(), 0, 0}), "reject non-finite positions");
  check(calculateGrid({}, 0, 4, {}, {}, 8).empty(), "reject empty grid");
  check(calculateGrid({}, 200, 4, {}, {}, 8).empty(), "bound grid allocation");
  check(calculateGrid({}, 4, 4, {{0, 0}}, {}, 8).empty(), "reject mismatched clue arrays");
  std::mt19937 random(42891);
  for (int test = 0; test < 150; ++test) {
    int width = 1 + int(random() % 24), height = 1 + int(random() % 24), radius = int(random() % 10);
    Chunk origin{-15, -10}; std::vector<Chunk> signs; std::vector<int> weights;
    for (int i = 0; i < 40; ++i) { signs.push_back({int(random() % 60) - 30, int(random() % 60) - 30}); weights.push_back(1 + int(random() % 3)); }
    auto grid = calculateGrid(origin, width, height, signs, weights, radius);
    for (int z = 0; z < height; ++z) for (int x = 0; x < width; ++x) {
      int expected = 0;
      for (size_t i = 0; i < signs.size(); ++i) if (std::abs(signs[i].x - origin.x - x) <= radius && std::abs(signs[i].z - origin.z - z) <= radius) expected += weights[i];
      check(grid[size_t(x + z * width)] == expected, "difference grid matches direct spatial scoring");
    }
  }
  check(filteredMaxId({5, 6, 7, 4000000, 8000000}) == 7, "isolate extreme entity ID outliers");
  check(filteredMaxId({0, -1, 1500000000}) == -1, "filter invalid entity IDs");
}
static ChunkSample sample(Chunk c, uint64_t world, uint64_t at) {
  ChunkSample s; s.chunk = c; s.world = world; s.at = at;
  SectionSample sec; sec.y = -1; sec.lightValid = sec.blocksValid = true; s.sections.push_back(sec); return s;
}
static void primeDetection() {
  PrimeFinder finder(2); auto first = sample({-3, -2}, 7, 1000);
  check(!finder.observe(first, {}, {}), "first light snapshot is a baseline");
  first.at = 2000; first.sections[0].light[0] = 0x10;
  auto marker = finder.observe(first, {}, {});
  check(marker && marker->reason == "Unnatural light", "detect changed high light nibble");
  check(marker && marker->position.x == -47 && marker->position.y == -16 && marker->position.z == -32, "decode negative section/block coordinates");
  check(!finder.observe(first, {}, {}), "unchanged lighting is silent");
  auto second = sample({2, 2}, 7, 3000); finder.observe(second, {}, {});
  second.sections[0].light[12] = 15;
  check(!finder.observe(second, {}, [](Position) { return true; }), "filter natural light-source changes");
  auto third = sample({3, 3}, 7, 4000); finder.observe(third, {}, {});
  check(finder.cacheSize() == 2, "bounded light LRU");
  third.sections[0].redstone.push_back({100, 99});
  check(bool(finder.observe(third, {}, {})), "detect a newly received redstone state");
  third.sections[0].redstone.clear();
  check(!finder.observe(third, {}, {}), "existing flagged chunk is updated without duplicate first alert");
  check(finder.markers().back().reason == "Redstone change", "retain evidence for removed redstone");
  auto own = sample({9, 9}, 7, 5000); finder.observe(own, {9, 9}, {});
  own.sections[0].light[0] = 1;
  check(!finder.observe(own, {9, 9}, {}), "exclude observer's own chunk");
  finder.pass({9, 9}); own.sections[0].light[0] = 2;
  check(!finder.observe(own, {}, {}), "exclude chunks previously visited below zero");
  auto above = sample({10, 10}, 7, 6000); above.sections[0].y = 1; finder.observe(above, {}, {});
  above.sections[0].light[0] = 1; check(!finder.observe(above, {}, {}), "ignore sections above Y zero");
  finder.retainLoaded({{9, 9}}); check(finder.cacheSize() == 1, "drop unloaded light baselines");
  auto newWorld = sample({9, 9}, 8, 7000); newWorld.sections[0].light[0] = 15;
  check(!finder.observe(newWorld, {}, {}), "world change is a fresh baseline");
  check(finder.markers().empty(), "clear detections on world change");
  auto transient = sample({2, 2}, 8, 8000); finder.observe(transient, {}, {});
  transient.sections[0].light[0] = 0xff;
  check(!finder.observe(transient, {}, {}, true), "packet chunk baselines are never detections");
  check(bool(finder.blockChange({48, -10, 48}, 99, true, 8, 9000, {})), "packet-only redstone update needs no prior light cache");
  check(!finder.blockChange({64, 10, 64}, 99, true, 8, 9000, {}), "packet redstone filter respects Y zero");
  check(!finder.blockChange({0, -10, 0}, 99, true, 8, 9000, {}), "packet redstone filter excludes current chunk");
  finder.reset(9, {0, 16});
  auto end = sample({7, 7}, 9, 10000);
  end.sections[0].y = 15;
  check(!finder.observe(end, {}, {}, true), "the End establishes a light baseline at the top of build height");
  end.sections[0].light[0] = 3;
  auto endLight = finder.observe(end, {}, {});
  check(endLight && endLight->position.y == 240, "the End detects light changes above Y zero");
  auto endRedstone = sample({8, 8}, 9, 10100);
  endRedstone.sections[0].y = 4;
  finder.observe(endRedstone, {}, {});
  endRedstone.sections[0].redstone.push_back({15, 99});
  auto snapshotMarker = finder.observe(endRedstone, {}, {});
  check(snapshotMarker && snapshotMarker->position.y == 64 && snapshotMarker->reason == "Redstone change",
        "the End detects redstone changes in chunk snapshots");
  check(bool(finder.blockChange({160, 80, 160}, 99, true, 9, 10200, {})), "the End accepts live redstone changes");
  check(!finder.blockChange({176, 256, 176}, 99, true, 9, 10200, {}), "the End rejects updates above build height");
  check(!finder.blockChange({176, -1, 176}, 99, true, 9, 10200, {}), "the End rejects updates below build height");
  finder.reset(10);
  check(!finder.blockChange({160, 80, 160}, 99, true, 10, 10300, {}), "returning to the Overworld restores the underground filter");
}
static EntitySample entity(int id, double x) { EntitySample e; e.id = id; e.position = {x, 20, 8}; e.type = "zombie"; e.hostile = true; return e; }
static void playerDetection() {
  std::vector<Chunk> loaded{{0, 0}, {1, 0}, {2, 0}};
  std::vector<EntitySample> received{entity(100, 8), entity(200, 24), entity(300000, 40)};
  PlayerFinder cold;
  cold.update(1000, 3, {8, 64, 8}, false, loaded, received, {});
  cold.update(5000, 3, {8, 64, 8}, false, loaded, received, {});
  check(cold.clueCount() == 0, "mid-session activation does not reinterpret all existing mobs");
  cold.update(5100, 3, {8, 64, 8}, false, loaded, {entity(300, 24), entity(400, 40)}, {});
  cold.update(27000, 3, {8, 64, 8}, false, loaded, {}, {});
  check(cold.clueCount() == 0 && cold.clusters().empty(), "late mobs in the starting area cannot create an age gap");

  PlayerFinder weak;
  for (auto t : {1000, 4000, 25000})
    weak.update(t, 3, {8, 64, 8}, true, loaded, {entity(100, 8), entity(300000, 40)}, {});
  check(weak.clueCount() == 1 && weak.clusters().empty() && weak.takeReports().empty(),
    "one ordinary clue never exposes a 441-chunk grid");

  PlayerFinder removed;
  removed.update(1000, 3, {}, true, loaded, received, {});
  removed.update(4000, 3, {}, true, loaded, {entity(300000, 40)}, {});
  check(!removed.clueCount(), "despawned entities do not count in a landing batch");
  PlayerFinder joined;
  joined.update(1000, 3, {8, 64, 8}, true, loaded, received, {});
  check(joined.warming(), "initial baseline window");
  joined.update(4000, 3, {8, 64, 8}, true, loaded, received, {});
  check(!joined.warming() && joined.clueCount() == 2, "infer old entity IDs from received load baseline");
  joined.update(4499, 3, {8, 64, 8}, false, loaded, received, {});
  check(joined.clusters().empty() && joined.takeReports().empty(), "landing clues settle for 500 ms after processing");
  joined.update(4500, 3, {8, 64, 8}, false, loaded, received, {});
  auto reports = joined.takeReports();
  check(reports.size() == 1 && reports[0].cells.size() == 420 && joined.clusters().size() == 1, "report a settled candidate area");
  check(reports[0].center.x == 16 && reports[0].peak.x == 1, "preserve the mean of a tied even-width grid");
  check(joined.takeReports().empty(), "reports are consumed once");
  joined.update(23000, 3, {8, 64, 8}, false, loaded, received, {});
  check(joined.takeReports().empty(), "do not repeat an already reported area");
  joined.update(24000, 4, {8, 64, 8}, false, loaded, received, {});
  check(joined.clueCount() == 0 && joined.clusters().empty(), "separate worlds and dimensions");
  joined.update(2000, 4, {8, 64, 8}, false, loaded, received, {});
  check(joined.warming(), "clock regression resets temporal state");
  joined.update(3000, 4, {5000, 64, 8}, false, loaded, received, {});
  check(joined.clueCount() == 0, "teleport cannot reuse chunk baselines");
}
static void reportTiming() {
  PlayerFinder finder;
  const Position here{8, 64, 8};
  const auto high = entity(300000, 8);
  finder.update(1000, 1, here, true, {}, {}, {});
  finder.update(9000, 1, here, true, {}, {high}, {});
  finder.update(11999, 1, here, false, {}, {high}, {});
  check(finder.warming(), "the three-second window starts with the first eligible entity");
  finder.update(12000, 1, here, false, {}, {high}, {});
  finder.update(13000, 1, here, false, {}, {entity(100, 8), entity(200, 24)}, {});
  finder.update(13600, 1, here, false, {}, {}, {});
  finder.update(33599, 1, here, false, {}, {}, {});
  check(finder.clueCount() == 2 && finder.clusters().empty(), "post-landing clues wait twenty seconds after acceptance");
  finder.update(33600, 1, here, false, {}, {}, {});
  check(finder.takeReports().size() == 1, "post-landing report at the deadline");
  finder.update(33700, 1, here, false, {}, {}, {10, 3});
  check(finder.clusters().empty(), "a previous report never overrides a higher evidence threshold");
  finder.update(33800, 1, here, false, {}, {}, {});
  check(finder.clusters().size() == 1 && finder.takeReports().empty(), "restoring the threshold does not repeat a notification");
  finder.update(74000, 1, here, false, {}, {}, {10, 2, 60000});
  check(finder.clusters().empty(), "expired evidence cannot leave an active area");

  PlayerFinder strong;
  for (auto t : {1000, 4000, 4500})
    strong.update(t, 1, here, true, {}, {entity(100, 8), entity(420100, 24)}, {});
  check(strong.clusters().size() == 1 && strong.clusters().front().peakAge == 120, "one age estimate at the 120-second cutoff qualifies");
}
static void areaEvidence() {
  PlayerFinder finder;
  const Position here{8, 64, 8};
  const Position away{16 * 12 + 8, 64, 8};
  finder.update(1000, 1, here, false, {}, {entity(300000, 8)}, {});
  finder.update(2000, 1, away, false, {}, {entity(100, 232), entity(200, 248)}, {});
  finder.update(2600, 1, away, false, {}, {}, {});
  check(finder.clueCount() == 2, "newly entered chunks can supply clues after a mid-session start");
  auto animal = entity(300001, 16 * 18 + 8); animal.hostile = false; animal.animal = true;
  finder.update(3000, 1, away, false, {}, {animal}, {});
  finder.update(3600, 1, {16 * 18 + 8, 64, 8}, false, {}, {}, {});
  check(finder.clusters().size() == 1 && finder.clusters().front().totalSigns == 1,
    "adult animal distance is measured at first sight and new activity settles the clues");
  const auto& area = finder.clusters().front();
  check(!area.uniform && area.peak.x < 10, "the age grid excludes chunks covered by fresh animal activity");

  PlayerFinder revisit;
  auto visit = [&](uint64_t now, int chunk, std::vector<EntitySample> mobs) {
    revisit.update(now, 1, {chunk * 16.0 + 8, 64, 8}, false, {{chunk, 0}}, mobs, {10, 2, 60000});
  };
  visit(1000, 0, {entity(300000, 8)});
  visit(2000, 10, {}); visit(3000, 20, {}); visit(80000, 10, {});
  visit(81000, 0, {entity(100, 8), entity(200, 8)}); visit(82000, 0, {});
  check(revisit.clueCount() == 0, "a short trip preserves the starting exclusion even with one-minute memory");
  visit(83000, 10, {}); visit(84000, 20, {}); visit(385000, 10, {});
  visit(386000, 0, {entity(300, 8), entity(400, 8)}); visit(387000, 0, {});
  check(revisit.clueCount() == 2, "over five minutes away allows a new baseline");

  PlayerFinder calibrated;
  auto oldAnimal = entity(300001, 88); oldAnimal.animal = true; oldAnimal.hostile = false;
  for (int t : {1000, 4000}) calibrated.update(t, 1, here, true, {}, {entity(300000, 8), oldAnimal}, {});
  auto distant = entity(345001, 488); distant.animal = true; distant.hostile = false;
  calibrated.update(49000, 1, here, false, {{30, 0}}, {distant}, {});
  check(calibrated.calibrated() && calibrated.rate() == 1000, "calibration uses the processed landing maximum");
  calibrated.update(50000, 1, here, false, {}, {entity(288000, 8), entity(288001, 24)}, {});
  calibrated.update(50600, 1, here, false, {}, {}, {});
  calibrated.update(70600, 1, here, false, {}, {}, {});
  check(calibrated.clusters().size() == 1 && calibrated.clusters().front().totalSigns == 0,
    "animal activity before the estimated start or outside the grid has no weight");
  calibrated.update(94000, 1, here, false, {}, {entity(390001, 8)}, {});
  calibrated.update(184000, 1, here, false, {}, {entity(480001, 8)}, {});
  calibrated.update(194000, 1, here, false, {}, {entity(500001, 8)}, {});
  check(calibrated.rate() == 1100, "calibration retains an overlapping window after three minutes");
}
static void refinement() {
  std::atomic<bool> cancelled{true};
  check(!refineAges({{1, {0, 0}, 0}, {2, {1, 0}, 0}}, &cancelled), "cancel refinement work");
  check(!refineAges({}), "empty refinement has no invented estimate");
  auto single = refineAges({{1, {2, -4}, 0}, {2, {2, -4}, 0}});
  check(single && single->uniqueChunks == 1 && !single->pinpointed, "one chunk cannot be pinpointed");
  std::vector<Observation> observations;
  for (int i = 0; i < 14; ++i) observations.push_back({1000 + i, {i - 7, (i % 3) - 1}, 1000});
  auto fit = refineAges(observations);
  check(fit && fit->uniqueChunks == 14 && fit->progress() >= 0 && fit->progress() <= 100 && std::isfinite(fit->correlation), "bounded finite age refinement");
  PlayerFinder finder;
  finder.update(1000, 1, {}, true, {}, {entity(100, 8), entity(5099, 424), entity(5100, 8), entity(5101, 8), entity(101, 440)}, {});
  Cluster area; area.clues.push_back({{100, {0, 0}, 2000}});
  auto samples = finder.refinementSamples(area);
  check(samples.size() == 2 && samples[0].at == 2000 && samples[1].id == 5099,
    "refinement preserves primary clues and enforces the 26-chunk and strict 5000-ID limits without chaining");
  observations.clear();
  for (int i = 0; i < 2048; ++i) observations.push_back({i + 1, {i < 1024 ? 0 : 1, 0}, 1});
  fit = refineAges(observations);
  check(fit && fit->limited && fit->uniqueChunks == 2 && !fit->pinpointed && fit->progress() <= 85, "large samples retain early and late observations without claiming a pinpoint");
  std::unordered_set<uint64_t> visited;
  for (int x = -10; x <= 10; ++x) for (int z = -10; z <= 10; ++z) visited.insert(key({x, z}));
  check(!unobservedGuide({}, {}, visited), "no guide when observation area is exhausted");
  visited.clear(); check(bool(unobservedGuide({}, {}, visited)), "suggest a chunk with unobserved coverage");
}
static void survey() {
  MobSurvey survey; survey.start(1000, {0, 64, 0}, {{0, 0}, {1, 0}}, {3, 10000, 3});
  std::vector<MobSample> mobs{{1, 11, {8, 64, 8}}, {2, 22, {12, 64, 8}}};
  survey.tick(1000, {}, mobs); survey.tick(4000, {}, mobs);
  check(survey.phase() == SurveyPhase::Leave, "survey baseline needs stable UUID samples");
  uint64_t now = 5000;
  for (int x = 80; x <= 400; x += 80, now += 1000) survey.tick(now, {double(x), 64, 0}, {});
  check(survey.phase() == SurveyPhase::Wait, "survey waits outside assumed simulation range");
  survey.tick(now + 10000, {400, 64, 0}, {}); now += 11000;
  check(survey.phase() == SurveyPhase::Return, "survey return begins after a complete away period");
  mobs[0].position.x += 4; mobs[1].position.x += 4;
  for (int x = 320; x >= 0; x -= 80, now += 1000) survey.tick(now, {double(x), 64, 0}, x == 0 ? mobs : std::vector<MobSample>{});
  survey.tick(now + 10000, {}, mobs);
  check(survey.phase() == SurveyPhase::Complete && survey.matched() == 2 && survey.moved() == 2, "compare same received UUIDs across observation gap");
  check(!survey.ranking().empty() && survey.ranking()[0].second == 1, "rank cells with supporting mob movement");
  survey.clear(); survey.start(1000, {}, {}, {}); survey.tick(2000, {200, 0, 0}, mobs); survey.tick(3000, {1000, 0, 0}, mobs);
  check(survey.phase() == SurveyPhase::Complete, "teleport cancels survey instead of fabricating movement evidence");
}
int main() {
  try { chunksAndGrid(); primeDetection(); playerDetection(); reportTiming(); areaEvidence(); refinement(); survey(); std::cout << "Activity checks passed: " << checks << '\n'; return 0; }
  catch (const std::exception& e) { std::cerr << "Activity check failed: " << e.what() << " after " << checks << " checks\n"; return 1; }
}
