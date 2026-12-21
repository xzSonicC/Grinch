// Vanilla 1.21.11 damage math, no game state: what a hit does given the gear on both sides.
// Formulas: CombatRules, LivingEntity.actuallyHurt, Player.attack, MaceItem. Enchant numbers
// and damage-type tags: the game's data files. Item tables: dumped from its item registry.
#pragma once
#include "core/game.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace grinch::bh::hearts {

struct WeaponStat { const char* id; float damage, speed; };
struct ArmorStat { const char* id; float armor, toughness; };

static const WeaponStat kWeapons[] = {
  {"copper_axe", 9.0f, 0.80f},
  {"copper_hoe", 1.0f, 2.00f},
  {"copper_pickaxe", 3.0f, 1.20f},
  {"copper_shovel", 3.5f, 1.00f},
  {"copper_spear", 2.0f, 1.18f},
  {"copper_sword", 5.0f, 1.60f},
  {"diamond_axe", 9.0f, 1.00f},
  {"diamond_hoe", 1.0f, 4.00f},
  {"diamond_pickaxe", 5.0f, 1.20f},
  {"diamond_shovel", 5.5f, 1.00f},
  {"diamond_spear", 4.0f, 0.95f},
  {"diamond_sword", 7.0f, 1.60f},
  {"golden_axe", 7.0f, 1.00f},
  {"golden_hoe", 1.0f, 1.00f},
  {"golden_pickaxe", 2.0f, 1.20f},
  {"golden_shovel", 2.5f, 1.00f},
  {"golden_spear", 1.0f, 1.05f},
  {"golden_sword", 4.0f, 1.60f},
  {"iron_axe", 9.0f, 0.90f},
  {"iron_hoe", 1.0f, 3.00f},
  {"iron_pickaxe", 4.0f, 1.20f},
  {"iron_shovel", 4.5f, 1.00f},
  {"iron_spear", 3.0f, 1.05f},
  {"iron_sword", 6.0f, 1.60f},
  {"mace", 6.0f, 0.60f},
  {"netherite_axe", 10.0f, 1.00f},
  {"netherite_hoe", 1.0f, 4.00f},
  {"netherite_pickaxe", 6.0f, 1.20f},
  {"netherite_shovel", 6.5f, 1.00f},
  {"netherite_spear", 5.0f, 0.87f},
  {"netherite_sword", 8.0f, 1.60f},
  {"stone_axe", 9.0f, 0.80f},
  {"stone_hoe", 1.0f, 2.00f},
  {"stone_pickaxe", 3.0f, 1.20f},
  {"stone_shovel", 3.5f, 1.00f},
  {"stone_spear", 2.0f, 1.33f},
  {"stone_sword", 5.0f, 1.60f},
  {"trident", 9.0f, 1.10f},
  {"wooden_axe", 7.0f, 0.80f},
  {"wooden_hoe", 1.0f, 1.00f},
  {"wooden_pickaxe", 2.0f, 1.20f},
  {"wooden_shovel", 2.5f, 1.00f},
  {"wooden_spear", 1.0f, 1.54f},
  {"wooden_sword", 4.0f, 1.60f},
};
static const ArmorStat kArmor[] = {
  {"chainmail_boots", 1.0f, 0.0f},
  {"chainmail_chestplate", 5.0f, 0.0f},
  {"chainmail_helmet", 2.0f, 0.0f},
  {"chainmail_leggings", 4.0f, 0.0f},
  {"copper_boots", 1.0f, 0.0f},
  {"copper_chestplate", 4.0f, 0.0f},
  {"copper_helmet", 2.0f, 0.0f},
  {"copper_leggings", 3.0f, 0.0f},
  {"diamond_boots", 3.0f, 2.0f},
  {"diamond_chestplate", 8.0f, 2.0f},
  {"diamond_helmet", 3.0f, 2.0f},
  {"diamond_leggings", 6.0f, 2.0f},
  {"golden_boots", 1.0f, 0.0f},
  {"golden_chestplate", 5.0f, 0.0f},
  {"golden_helmet", 2.0f, 0.0f},
  {"golden_leggings", 3.0f, 0.0f},
  {"iron_boots", 2.0f, 0.0f},
  {"iron_chestplate", 6.0f, 0.0f},
  {"iron_helmet", 2.0f, 0.0f},
  {"iron_leggings", 5.0f, 0.0f},
  {"leather_boots", 1.0f, 0.0f},
  {"leather_chestplate", 3.0f, 0.0f},
  {"leather_helmet", 1.0f, 0.0f},
  {"leather_leggings", 2.0f, 0.0f},
  {"netherite_boots", 3.0f, 3.0f},
  {"netherite_chestplate", 8.0f, 3.0f},
  {"netherite_helmet", 3.0f, 3.0f},
  {"netherite_leggings", 6.0f, 3.0f},
  {"turtle_helmet", 2.0f, 0.0f},
};

// "minecraft:netherite_sword" or "netherite_sword" -> "netherite_sword"
inline const char* bareId(const std::string& s) {
  return s.compare(0, 10, "minecraft:") == 0 ? s.c_str() + 10 : s.c_str();
}

inline const WeaponStat* weaponOf(const std::string& item) {
  const char* id = bareId(item);
  for (auto& w : kWeapons) if (!strcmp(w.id, id)) return &w;
  return nullptr;
}
inline float weaponDamage(const std::string& item) { auto* w = weaponOf(item); return w ? w->damage : 1.f; } // a fist is 1
inline float weaponSpeed(const std::string& item) { auto* w = weaponOf(item); return w ? w->speed : 4.f; }

inline void armorTotals(const GearInfo& g, float& armor, float& toughness) {
  armor = toughness = 0.f;
  for (auto& piece : g.armor) {
    const char* id = bareId(piece);
    for (auto& a : kArmor)
      if (!strcmp(a.id, id)) { armor += a.armor; toughness += a.toughness; break; }
  }
}

// ---- damage-type tags (data/minecraft/tags/damage_type)
inline bool typeIn(const std::string& type, std::initializer_list<const char*> ids) {
  const char* id = bareId(type);
  for (auto* x : ids) if (!strcmp(x, id)) return true;
  return false;
}
inline bool bypassesArmor(const std::string& t) {
  return typeIn(t, { "on_fire", "in_wall", "cramming", "drown", "fly_into_wall", "generic", "wither", "dragon_breath", "starve", "fall",
                     "ender_pearl", "freeze", "stalagmite", "magic", "indirect_magic", "out_of_world", "generic_kill", "sonic_boom", "outside_border" });
}
inline bool isFire(const std::string& t) { return typeIn(t, { "in_fire", "campfire", "on_fire", "lava", "hot_floor", "unattributed_fireball", "fireball" }); }
inline bool isFall(const std::string& t) { return typeIn(t, { "fall", "ender_pearl", "stalagmite" }); }
inline bool isExplosion(const std::string& t) { return typeIn(t, { "fireworks", "explosion", "player_explosion", "bad_respawn_point" }); }
inline bool isProjectile(const std::string& t) {
  return typeIn(t, { "arrow", "trident", "mob_projectile", "unattributed_fireball", "fireball", "wither_skull", "thrown", "wind_charge" });
}
inline bool isMelee(const std::string& t) { return typeIn(t, { "player_attack", "mace_smash" }); }

// Protection levels that count against this damage type (each enchant's damage_protection).
inline int epfFor(const GearInfo& g, const std::string& t) {
  if (typeIn(t, { "sonic_boom" })) return 0;                     // bypasses_enchantments
  if (typeIn(t, { "out_of_world", "generic_kill" })) return 0;   // bypasses_invulnerability
  int epf = g.protection;
  if (isFire(t)) epf += 2 * g.fireProt;
  if (isFall(t)) epf += 3 * g.featherFall;
  if (isExplosion(t)) epf += 2 * g.blastProt;
  if (isProjectile(t)) epf += 2 * g.projProt;
  return epf;
}

// ---- LivingEntity.actuallyHurt, in its order: armor, Resistance, protection
inline float afterArmor(float dmg, float armor, float toughness, int breach = 0) {
  float f = 2.f + toughness / 4.f;
  float g = std::clamp(armor - dmg / f, armor * 0.2f, 20.f);
  float h = g / 25.f;
  h = std::clamp(h * (1.f - 0.15f * breach), 0.f, 1.f); // Breach: armor_effectiveness -0.15 per level
  return dmg * (1.f - h);
}
inline float afterResistance(float dmg, int level) { return dmg * std::max(0, 25 - 5 * level) / 25.f; }
inline float afterProtection(float dmg, int epf) { return dmg * (1.f - std::clamp((float)epf, 0.f, 20.f) / 25.f); }

// Raw damage -> what reaches health + absorption.
inline float applyDefenses(float raw, const std::string& type, const GearInfo& victim, int resistance, int breach = 0) {
  float dmg = raw;
  if (!bypassesArmor(type)) {
    float armor, tough;
    armorTotals(victim, armor, tough);
    dmg = afterArmor(dmg, armor, tough, breach);
  }
  if (!typeIn(type, { "starve", "out_of_world", "generic_kill" })) dmg = afterResistance(dmg, resistance);
  if (dmg <= 0.f) return 0.f;
  return afterProtection(dmg, epfFor(victim, type));
}

// ---- raw damage by source
// Mace: 4/block for the first 3, 2/block to 8, then 1/block; Density adds 0.5 per level per block.
inline float maceBonus(float fallen, int density) {
  if (fallen <= 1.5f) return 0.f;
  float smash = fallen <= 3.f ? 4.f * fallen : fallen <= 8.f ? 12.f + 2.f * (fallen - 3.f) : 22.f + (fallen - 8.f);
  return smash + (density > 0 ? 0.5f * density * fallen : 0.f);
}

// Player.attack: charge scales base by 0.2 + 0.8c^2 and the enchant bonus by c; a crit is x1.5 on base.
inline float meleeRaw(const std::string& weapon, const GearInfo& attacker, float charge, bool crit, float fallen) {
  charge = std::clamp(charge, 0.f, 1.f);
  float base = weaponDamage(weapon) + 3.f * attacker.strength - 4.f * attacker.weakness;
  base = std::max(0.f, base) * (0.2f + charge * charge * 0.8f);
  float bonus = (attacker.sharpness > 0 ? 1.f + 0.5f * (attacker.sharpness - 1) : 0.f) * charge;
  if (crit && charge > 0.9f) base *= 1.5f;
  float dmg = base + bonus;
  if (!strcmp(bareId(weapon), "mace")) dmg += maceBonus(fallen, attacker.density);
  return dmg;
}

// A fully drawn arrow: speed 3 x (2 + Power), rounded up; crit arrows add 0..(d/2+1), the middle of it here.
inline float arrowRaw(const GearInfo& shooter) {
  float base = 2.f + (shooter.power > 0 ? 1.f + 0.5f * (shooter.power - 1) : 0.f);
  float d = std::ceil(3.f * base);
  return d + (d / 2.f + 1.f) * 0.5f;
}

// LivingEntity.calculateFallDamage: floor(distance - 3 safe blocks).
inline float fallRaw(float distance) { return std::max(0.f, std::floor(distance + 1e-6f - 3.f)); }

// Sources with one amount (fire tick, lava, ...). -1 = depends on more than the type.
inline float fixedRaw(const std::string& t) {
  if (typeIn(t, { "in_fire", "campfire", "on_fire", "hot_floor", "cactus", "starve", "in_wall", "wither", "freeze",
                  "sweet_berry_bush", "outside_border", "generic", "magic", "dry_out" })) return 1.f; // magic: poison ticks
  if (typeIn(t, { "lava" })) return 4.f;
  if (typeIn(t, { "drown" })) return 2.f;
  if (typeIn(t, { "ender_pearl", "fireworks", "lightning_bolt" })) return 5.f;
  if (typeIn(t, { "cramming", "fireball", "unattributed_fireball" })) return 6.f;
  if (typeIn(t, { "trident" })) return 8.f;
  if (typeIn(t, { "sonic_boom" })) return 10.f;
  if (typeIn(t, { "indirect_magic" })) return 12.f;  // a thrown Harming II
  if (typeIn(t, { "thorns" })) return 2.5f;          // 1..4
  if (typeIn(t, { "wind_charge" })) return 1.f;
  return -1.f;
}

} // namespace grinch::bh::hearts
