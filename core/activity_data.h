// Read-only client-world observations shared by activity modules and game adapters.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <cmath>

namespace grinch::activity {
struct Chunk {
  int x = 0, z = 0;
  bool operator==(const Chunk& b) const { return x == b.x && z == b.z; }
  bool operator!=(const Chunk& b) const { return !(*this == b); }
};
inline uint64_t key(Chunk c) { return (uint64_t(uint32_t(c.x)) << 32) | uint32_t(c.z); }
inline Chunk unpack(uint64_t k) { return {int(int32_t(k >> 32)), int(int32_t(uint32_t(k)))}; }
inline int chunkAt(double coordinate) { return int(std::floor(coordinate / 16.0)); }
inline bool validChunk(Chunk c) { return std::abs(int64_t(c.x)) <= 1875000 && std::abs(int64_t(c.z)) <= 1875000; }
struct Position { double x = 0, y = 0, z = 0; };
inline bool valid(Position p) {
  return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
         std::abs(p.x) <= 30000000.0 && std::abs(p.z) <= 30000000.0 && p.y >= -2048 && p.y <= 2048;
}
inline Chunk chunkOf(Position p) { return {chunkAt(p.x), chunkAt(p.z)}; }
inline double distanceXZ(Position a, Position b) { return std::hypot(a.x - b.x, a.z - b.z); }
struct RedstoneCell { uint16_t index = 0; int state = 0; };
struct SectionRange {
  int begin = -128, end = 0;
  bool contains(int y) const { return y >= begin && y < end; }
};
struct SectionSample {
  int y = 0;
  bool lightValid = false, blocksValid = false;
  std::array<uint8_t, 2048> light{};
  std::vector<RedstoneCell> redstone; // sorted by local (y * 256 + z * 16 + x)
};
struct ChunkSample { Chunk chunk; uint64_t world = 0, at = 0; std::vector<SectionSample> sections; };
enum Capability : unsigned { LoadedChunks = 1, BlockLight = 2, RedstoneStates = 4, IncomingPackets = 8 };
enum class EventKind { Light = 1, LightBaseline = 2, Blocks = 3, Point = 4, EntityPoint = 5, ChunkLoaded = 6, Reset = 7 };
struct Event {
  EventKind kind = EventKind::Reset;
  uint64_t sequence = 0, revision = 0, at = 0;
  Chunk chunk;
  int section = 0, auxiliary = 0;
  Position position;
  std::vector<uint8_t> light;
  std::vector<int> changes; // bounded (x,y,z,stateId,isRedstone) tuples
  std::string detail;
};
inline bool decodePalette(const std::vector<uint64_t>& words, int bits, std::array<uint32_t, 4096>& out) {
  if (bits == 0) { if (!words.empty()) return false; out.fill(0); return true; }
  if (bits < 1 || bits > 32) return false;
  int perLong = 64 / bits;
  if (words.size() < size_t((4096 + perLong - 1) / perLong) || words.size() > 4096) return false;
  uint64_t mask = (uint64_t(1) << bits) - 1;
  for (int i = 0; i < 4096; ++i) out[size_t(i)] = uint32_t((words[size_t(i / perLong)] >> ((i % perLong) * bits)) & mask);
  return true;
}
inline bool redstoneBlock(std::string name) {
  if (name.compare(0, 10, "minecraft:") == 0) name.erase(0, 10);
  static const char* exact[] = {"redstone_wire", "repeater", "comparator", "redstone_torch",
    "redstone_wall_torch", "redstone_lamp", "observer", "piston", "sticky_piston", "piston_head",
    "moving_piston", "dispenser", "dropper", "hopper", "note_block", "daylight_detector", "lever",
    "tripwire_hook", "target", "crafter", "redstone_block"};
  for (const char* n : exact) if (name == n) return true;
  return name.size() >= 7 && (name.find("_button") != std::string::npos || name.find("_pressure_plate") != std::string::npos);
}
} // namespace grinch::activity
