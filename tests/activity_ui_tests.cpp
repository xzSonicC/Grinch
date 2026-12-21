#include "core/client.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <typeinfo>
#include <unordered_set>

using namespace grinch;
static int checks = 0;
static void check(bool ok, const char* message) { ++checks; if (!ok) throw std::runtime_error(message); }
class MockGame final : public Game {
public:
  int step = 0;
  int slotClicks = 0;
  int blockScans = 0;
  uint64_t world = 1;
  std::vector<std::pair<Vec3, std::string>> blocks;
  std::vector<std::string> commands;
  void attack(uint64_t) override {} void leftClick() override {} void swapAttack(uint64_t, int, bool) override {}
  void useItem() override {} void useItemOn(Vec3, Vec3, int) override {} void setRotation(float, float, bool) override {}
  void setKey(int, bool) override {} void jump() override {} void setSprint(bool) override {} void dropHeld(bool) override {}
  void clickSlot(int, int, const char*) override { ++slotClicks; } void setHotbar(int) override {} void closeScreen() override {}
  void setTimer(float) override {} void sendChat(const std::string& command) override { commands.push_back(command); }
  bool blockAt(const Vec3&) override { return false; } void holdFakeLag(bool) override {}
  void executeOnGameThread(std::function<void()> fn) override { fn(); }
  unsigned activityCapabilities() override { return activity::LoadedChunks | activity::BlockLight | activity::RedstoneStates; }
  uint64_t activityWorld() override { return world; }
  void blockScanSections(const Vec3&, int, std::vector<BlockScanSection>& out) override {
    ++blockScans;
    out.clear();
    for (int x = -1; x <= 1; ++x)
      for (int z = -1; z <= 1; ++z) out.push_back({{x, z}, 4});
  }
  void scanBlockSection(BlockScanSection section, const BlockScanTargets& targets, std::vector<Vec3>& out) override {
    out.clear();
    for (const auto& block : blocks) {
      const Vec3& p = block.first;
      if (activity::chunkAt(p.x) == section.chunk.x && activity::chunkAt(p.z) == section.chunk.z &&
          activity::chunkAt(p.y) == section.y && targets.count(block.second)) out.push_back(p);
    }
  }
  bool blockScanBox(const Vec3& cell, const BlockScanTargets& targets, Box3& box, uint32_t& color) override {
    for (const auto& block : blocks) {
      if (cell.distToSqr(block.first) != 0) continue;
      auto target = targets.find(block.second);
      if (target == targets.end()) return false;
      box = {cell, cell + Vec3(1, .5f, 1)};
      color = target->second;
      return true;
    }
    return false;
  }
  bool loadedActivityChunks(std::vector<activity::Chunk>& out) override { out = {{1, 0}}; return true; }
  bool readActivityChunk(activity::Chunk c, activity::ChunkSample& out) override {
    out = {}; out.chunk = c; out.world = 1; out.at = 5000 + step * 100;
    activity::SectionSample section; section.y = -1; section.lightValid = section.blocksValid = true;
    section.light[0] = step ? 0x0f : 0; out.sections.push_back(section); return true;
  }
  int blockIndexAt(const Vec3&, const std::vector<std::string>&) override { return -1; }
};
struct Canvas {
  int triangles = 0;
  int mapCells = 0;
  std::vector<uint32_t> colors;
  std::vector<std::string> text;
  DrawList list() {
    DrawList dl;
    dl.line = [&](Vec2, Vec2, uint32_t c, float) { colors.push_back(c); };
    dl.triangleFilled = [&](Vec2, Vec2, Vec2, uint32_t c) { ++triangles; colors.push_back(c); };
    dl.rectFilled = [&](Vec2 p, Vec2 q, uint32_t c, float) {
      if (q.x - p.x == 4 && q.y - p.y == 4) ++mapCells;
      colors.push_back(c);
    };
    dl.rectOutline = [&](Vec2, Vec2, uint32_t c, float, float) { colors.push_back(c); };
    dl.circle = [&](Vec2, float, uint32_t c, int, float) { colors.push_back(c); };
    dl.circleFilled = [&](Vec2, float, uint32_t c, uint32_t, int) { colors.push_back(c); };
    dl.text = [&](Vec2, const std::string& t, uint32_t c, float) { text.push_back(t); colors.push_back(c); };
    dl.textSize = [](const std::string& t, float size) { return Vec2(float(t.size()) * size * .5f, size); };
    dl.bezier = [&](Vec2, Vec2, Vec2, uint32_t c, float) { colors.push_back(c); };
    return dl;
  }
};
static void playerBypass() {
  ModuleManager mm; register_activity_modules(mm);
  auto* player = mm.byId("player-bypass");
  check(player != nullptr, "Player Bypass is registered");
  for (auto id : {"player-bypass-chat", "player-bypass-popup", "player-bypass-sound", "player-bypass-pinpoint"})
    player->find(id)->b = false;
  MockGame game; GameSnapshot snap;
  snap.inGame = true; snap.windowW = 1280; snap.windowH = 720;
  snap.self.pos = {8, 64, 8}; snap.self.eye = {8, 66, 8}; snap.self.ageTicks = 1;
  snap.cameraEye = {8, 66, -40}; snap.cameraYaw = 0; snap.cameraPitch = 15;
  EntityInfo mob; mob.kind = EntKind::Hostile; mob.typeName = "minecraft:zombie"; mob.pos = {24, 64, 8};
  mob.id = 100; snap.entities.push_back(mob);
  mob.id = 300000; snap.entities.push_back(mob);
  player->setEnabled(true);
  auto tick = [&](uint64_t now) { snap.time = now; player->behavior->tick(*player, game, snap); };
  Canvas canvas; auto dl = canvas.list();
  auto draw = [&] { canvas = {}; player->behavior->draw2D(*player, snap, dl); };
  auto shown = [&](const char* text) { return std::find(canvas.text.begin(), canvas.text.end(), text) != canvas.text.end(); };
  tick(1000); tick(4000); tick(26000); draw();
  check(canvas.triangles == 0 && shown("No candidate area"), "an unreported clue draws no world tiles or candidate");
  check(canvas.mapCells == 1, "only the observer appears on an empty mini-map");
  mob.id = 200; snap.entities.push_back(mob);
  tick(27000); tick(27599); draw();
  check(canvas.triangles == 0, "a pending second clue cannot paint the world");
  tick(27600); draw();
  check(canvas.triangles > 0 && canvas.triangles <= 162 && shown("Search boundary"), "a uniform grid displays its perimeter and center");
  check(canvas.mapCells == 82, "mini-map draws 80 perimeter cells, one center, and the observer");
  game.world++; snap.self.ageTicks = 500;
  tick(28000); draw();
  check(canvas.triangles == 0 && canvas.mapCells == 1 && shown("No candidate area"), "changing worlds clears the candidate display");

  // A symmetric sequence of progressively newer rings has a strong, interior fit.
  game.world++; snap.self.ageTicks = 1;
  player->find("player-bypass-pinpoint")->b = true;
  snap.entities.clear();
  mob.id = 100;
  for (int r = 1; r <= 6; ++r) {
    for (auto c : {activity::Chunk{-r, 0}, activity::Chunk{r, 0}, activity::Chunk{0, -r}, activity::Chunk{0, r}}) {
      mob.pos = {8.f + 16.f * c.x, 64, 8.f + 16.f * c.z}; ++mob.id;
      snap.entities.push_back(mob);
    }
  }
  mob.id = 300000; snap.entities.push_back(mob);
  tick(29000); tick(32000); tick(32500);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  do {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    tick(32550); draw();
  } while (!shown("Narrowed to 3 x 3") && std::chrono::steady_clock::now() < deadline);
  check(shown("Narrowed to 3 x 3") && canvas.mapCells == 10, "a strong fit replaces the full grid with nine cells and the observer");
  check(canvas.triangles == 18 && !shown("Observation guide"), "a narrowed estimate renders only the nine tiles");
  player->setEnabled(false);
}
static void blockEsp() {
  ModuleManager mm;
  register_builtin_modules(mm);
  auto* esp = mm.byId("block-esp");
  check(esp != nullptr, "Block ESP registers through the built-in module manager");
  esp->find("block-esp-emerald")->b = false;
  MockGame game;
  game.blocks = {{{2, 64, 6}, "deepslate_diamond_ore"}, {{3, 64, 7}, "emerald_ore"}, {{4, 64, 8}, "end_rod"}};
  GameSnapshot snap;
  snap.inGame = true;
  snap.time = 1000;
  snap.self.pos = {1, 64, 1};
  snap.cameraEye = {1, 66, 1};
  Canvas canvas;
  auto draw = [&] {
    canvas = {};
    auto dl = canvas.list();
    esp->behavior->draw2D(*esp, snap, dl);
  };
  auto update = [&] {
    esp->behavior->frame(*esp, game, snap);
    esp->behavior->tick(*esp, game, snap);
    draw();
  };
  esp->setEnabled(true);
  update();
  check(canvas.triangles > 0, "nearby targets render while farther sections are still being scanned");
  snap.self.pos.x += 1;
  snap.time += 50;
  update();
  check(game.blockScans == 1, "crossing a block boundary preserves scan progress");
  check(std::count(canvas.colors.begin(), canvas.colors.end(), 0xFF55E0FFu) > 0, "diamond includes deepslate diamond ore");
  esp->find("block-esp-diamond")->b = false;
  esp->find("block-esp-emerald")->b = true;
  snap.time += 50;
  update();
  check(std::count(canvas.colors.begin(), canvas.colors.end(), 0xFF55E07Fu) > 0 &&
        std::count(canvas.colors.begin(), canvas.colors.end(), 0xFF55E0FFu) == 0, "changing one target clears the old snapshot");
  esp->find("block-esp-emerald")->b = false;
  esp->find("block-esp-custom")->s = " minecraft:END_ROD , ";
  snap.time += 50;
  update();
  check(std::count(canvas.colors.begin(), canvas.colors.end(), 0xFFE2E8B0u) > 0, "custom IDs normalize and use the registry name");
  snap.time += 50;
  update();
  game.blocks.clear();
  snap.time += 750;
  update();
  snap.time += 50;
  update();
  check(canvas.colors.empty(), "a stationary scan removes a mined block");
  game.blocks.push_back({{4, 64, 8}, "end_rod"});
  ++game.world;
  snap.time += 50;
  update();
  check(!canvas.colors.empty(), "a new world starts a fresh scan before the old timer expires");
  ++game.world;
  esp->behavior->frame(*esp, game, snap);
  draw();
  check(canvas.colors.empty(), "changing worlds clears old visuals before the next scan");
}

int main(int argc, char** argv) {
  try {
    if (argc > 1 && std::string(argv[1]) == "--player-bypass") {
      playerBypass();
      std::cout << "Player Bypass checks passed: " << checks << '\n';
      return 0;
    }
    if (argc > 1 && std::string(argv[1]) == "--block-esp") {
      blockEsp();
      std::cout << "Block ESP checks passed: " << checks << '\n';
      return 0;
    }
    ModuleManager mm; register_activity_modules(mm); register_activity_modules(mm);
    check(mm.modules.size() == 2, "activity registration is idempotent");
    auto* prime = mm.byId("prime-chunk-finder"); auto* player = mm.byId("player-bypass");
    check(prime && player && prime->category == Category::Utility && player->category == Category::Visual, "modules use Grinch categories");
    check(typeid(*prime->behavior) != typeid(Behavior) && typeid(*player->behavior) != typeid(Behavior), "both factories create real behaviors");
    std::unordered_set<std::string> ids;
    for (const auto& module : mm.modules) for (const auto& setting : module->settings) {
      check(ids.insert(setting.id).second && setting.id.find(module->id + "-") == 0, "unique setting IDs use module prefixes");
      nlohmann::json serialized; setting.toJson(serialized);
      check(serialized.contains("v") && serialized.contains("t"), "settings participate in Grinch's existing config/UI contract");
    }
    check(!player->bval("player-bypass-auto-tp"), "server command automation defaults off");
    client().mm().add(Module("options", "Options", "", Category::Options, std::make_unique<Behavior>(), {
      Setting::Float("options-gui-hue", "GUI Theme", 120, 0, 360, 1, 0)}));
    MockGame game; GameSnapshot snap; snap.inGame = true; snap.time = 5000; snap.windowW = 1280; snap.windowH = 720;
    snap.self.pos = {8, 64, 8}; snap.self.eye = {8, 66, 8}; snap.self.ageTicks = 500;
    snap.cameraEye = {8, 66, -40}; snap.cameraYaw = 0; snap.cameraPitch = 15;
    prime->find("prime-chunk-finder-sound")->b = false; prime->find("prime-chunk-finder-popup")->b = false; prime->find("prime-chunk-finder-chat")->b = false;
    prime->setEnabled(true); prime->behavior->tick(*prime, game, snap);
    game.step = 1; snap.time = 5100; prime->behavior->tick(*prime, game, snap);
    Canvas canvas; auto dl = canvas.list(); prime->behavior->draw2D(*prime, snap, dl);
    check(canvas.triangles >= 2, "flagged chunks render filled projected tiles");
    check(std::find(canvas.text.begin(), canvas.text.end(), "Prime Chunk Finder") != canvas.text.end(), "prime status card is drawn");
    check(std::find(canvas.colors.begin(), canvas.colors.end(), theme::hueColor(120)) != canvas.colors.end(), "prime visuals follow the live Grinch GUI hue");
    check(prime->hudW > 0 && prime->hudH > 0, "prime card reports drag bounds to the existing HUD editor");
    prime->find("prime-chunk-finder-theme")->b = false; prime->find("prime-chunk-finder-color")->color = 0xff123456;
    canvas = {}; dl = canvas.list(); prime->behavior->draw2D(*prime, snap, dl);
    check(std::find(canvas.colors.begin(), canvas.colors.end(), 0xff123456u) != canvas.colors.end(), "custom color overrides theme color");
    player->setEnabled(true); player->behavior->tick(*player, game, snap);
    canvas = {}; dl = canvas.list(); player->behavior->draw2D(*player, snap, dl);
    check(std::find(canvas.text.begin(), canvas.text.end(), "Player Bypass") != canvas.text.end(), "player status/refinement card is drawn");
    check(std::find(canvas.colors.begin(), canvas.colors.end(), theme::hueColor(120)) != canvas.colors.end(), "player HUD follows the same live theme hue");
    check(player->hudW == 310 && player->hudH == 256, "mini-map card publishes its complete HUD bounds");
    check(std::any_of(canvas.text.begin(), canvas.text.end(), [](const auto& t) { return t.find("unconfirmed") != std::string::npos; }), "inference is visibly identified as unconfirmed");
    player->hudPinned = false; canvas = {}; dl = canvas.list(); player->behavior->draw2D(*player, snap, dl);
    check(player->hudW == 0 && player->hudH == 0, "HUD visibility obeys Grinch's pinned/editor state");
    prime->setEnabled(false); player->setEnabled(false);
    check(prime->hudW == 0 && player->hudW == 0, "disable clears HUD state and joins refinement work");
    canvas = {}; dl = canvas.list(); prime->behavior->draw2D(*prime, snap, dl); player->behavior->draw2D(*player, snap, dl);
    check(canvas.text.empty() && canvas.colors.empty(), "disabled modules draw nothing");
    check(game.commands.empty(), "default module behavior never sends a server command");
    player->find("player-bypass-auto-tp")->b = true; player->find("player-bypass-max-rtps")->f = 1;
    player->find("player-bypass-menu-item")->s = "Forest";
    player->setEnabled(true);
    for (uint64_t time : {10000ull, 14000ull, 29000ull}) { snap.time = time; player->behavior->tick(*player, game, snap); }
    check(game.commands.size() == 1 && game.commands[0] == "/rtp", "opt-in command is sent only after baseline and scan delay");
    snap.time = 29100; snap.onScreen = true; snap.openContainerId = 1; snap.openContainerSize = 45; snap.containerSlots.resize(45);
    snap.containerSlots[0].empty = false; snap.containerSlots[0].display = "Forest world";
    player->behavior->tick(*player, game, snap);
    check(game.slotClicks == 1, "the last permitted teleport can still complete its menu selection");
    snap.time = 40000; snap.onScreen = false; snap.containerSlots.clear(); player->behavior->tick(*player, game, snap);
    check(game.commands.size() == 1, "activation command limit prevents further sends");
    player->setEnabled(false); player->find("player-bypass-max-rtps")->f = 0;
    player->find("player-bypass-tp-command")->s = "/rtp\n/help"; player->setEnabled(true);
    for (uint64_t time : {50000ull, 54000ull, 69000ull}) { snap.time = time; player->behavior->tick(*player, game, snap); }
    check(game.commands.size() == 1, "reject a multi-line configured command");
    player->setEnabled(false);

    client().setWorldModulesAvailable(false);
    client().init(&game);
    auto* cosmeticHud = client().mm().byId("hud");
    auto* worldModule = client().mm().byId("prime-chunk-finder");
    check(cosmeticHud && worldModule, "the main client registers cosmetic and world modules");
    client().setModuleEnabled(worldModule, true);
    check(!worldModule->enabled.load() && client().game() == nullptr,
          "the multiplayer menu cannot activate a world module");
    client().setModuleEnabled(cosmeticHud, true);
    cosmeticHud->find("hud-lower-case")->b = false;
    int snapshots = 0;
    client().setSnapshotProvider([&](GameSnapshot&) { ++snapshots; });
    canvas = {};
    dl = canvas.list();
    client().frame(dl, 1280, 720);
    check(snapshots == 0 && game.commands.size() == 1,
          "the cosmetic frame never reads the world or sends gameplay commands");
    check(std::any_of(canvas.text.begin(), canvas.text.end(),
        [](const auto& label) { return label.rfind("Grinch", 0) == 0; }),
        "the cosmetic HUD shows the Grinch watermark");
    client().shutdown();
    std::cout << "Activity UI/config checks passed: " << checks << '\n'; return 0;
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
