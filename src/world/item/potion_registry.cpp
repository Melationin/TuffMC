#include "tuff/world/item/potion_registry.hpp"
#include "tuff/core/flat_hash_map.hpp"
#include "tuff/core/hash.hpp"
#include "tuff/world/item/item.hpp"

#include <array>
#include <string>
#include <vector>

namespace tuff {
namespace {

const std::vector<PotionDef> &buildPotionRegistry() {
  static const std::array<MobEffectInstance, 0> kEmptyEffects{};
  static const std::array<MobEffectInstance, 1> kNightVision{
      {MobEffectInstance{MobEffectId::NightVision, 3600, 0}}};
  static const std::array<MobEffectInstance, 1> kLongNightVision{
      {MobEffectInstance{MobEffectId::NightVision, 9600, 0}}};
  static const std::array<MobEffectInstance, 1> kInvisibility{
      {MobEffectInstance{MobEffectId::Invisibility, 3600, 0}}};
  static const std::array<MobEffectInstance, 1> kLongInvisibility{
      {MobEffectInstance{MobEffectId::Invisibility, 9600, 0}}};
  static const std::array<MobEffectInstance, 1> kLeaping{
      {MobEffectInstance{MobEffectId::JumpBoost, 3600, 0}}};
  static const std::array<MobEffectInstance, 1> kLongLeaping{
      {MobEffectInstance{MobEffectId::JumpBoost, 9600, 0}}};
  static const std::array<MobEffectInstance, 1> kStrongLeaping{
      {MobEffectInstance{MobEffectId::JumpBoost, 1800, 1}}};
  static const std::array<MobEffectInstance, 1> kFireResistance{
      {MobEffectInstance{MobEffectId::FireResistance, 3600, 0}}};
  static const std::array<MobEffectInstance, 1> kLongFireResistance{
      {MobEffectInstance{MobEffectId::FireResistance, 9600, 0}}};
  static const std::array<MobEffectInstance, 1> kSwiftness{
      {MobEffectInstance{MobEffectId::Speed, 3600, 0}}};
  static const std::array<MobEffectInstance, 1> kLongSwiftness{
      {MobEffectInstance{MobEffectId::Speed, 9600, 0}}};
  static const std::array<MobEffectInstance, 1> kStrongSwiftness{
      {MobEffectInstance{MobEffectId::Speed, 1800, 1}}};
  static const std::array<MobEffectInstance, 1> kSlowness{
      {MobEffectInstance{MobEffectId::Slowness, 1800, 0}}};
  static const std::array<MobEffectInstance, 1> kLongSlowness{
      {MobEffectInstance{MobEffectId::Slowness, 4800, 0}}};
  static const std::array<MobEffectInstance, 1> kStrongSlowness{
      {MobEffectInstance{MobEffectId::Slowness, 400, 3}}};
  static const std::array<MobEffectInstance, 2> kTurtleMaster{
      {MobEffectInstance{MobEffectId::Slowness, 400, 3},
       MobEffectInstance{MobEffectId::Resistance, 400, 2}}};
  static const std::array<MobEffectInstance, 2> kLongTurtleMaster{
      {MobEffectInstance{MobEffectId::Slowness, 800, 3},
       MobEffectInstance{MobEffectId::Resistance, 800, 2}}};
  static const std::array<MobEffectInstance, 2> kStrongTurtleMaster{
      {MobEffectInstance{MobEffectId::Slowness, 400, 5},
       MobEffectInstance{MobEffectId::Resistance, 400, 3}}};
  static const std::array<MobEffectInstance, 1> kWaterBreathing{
      {MobEffectInstance{MobEffectId::WaterBreathing, 3600, 0}}};
  static const std::array<MobEffectInstance, 1> kLongWaterBreathing{
      {MobEffectInstance{MobEffectId::WaterBreathing, 9600, 0}}};
  static const std::array<MobEffectInstance, 1> kHealing{
      {MobEffectInstance{MobEffectId::InstantHealth, 1, 0}}};
  static const std::array<MobEffectInstance, 1> kStrongHealing{
      {MobEffectInstance{MobEffectId::InstantHealth, 1, 1}}};
  static const std::array<MobEffectInstance, 1> kHarming{
      {MobEffectInstance{MobEffectId::InstantDamage, 1, 0}}};
  static const std::array<MobEffectInstance, 1> kStrongHarming{
      {MobEffectInstance{MobEffectId::InstantDamage, 1, 1}}};
  static const std::array<MobEffectInstance, 1> kPoison{
      {MobEffectInstance{MobEffectId::Poison, 900, 0}}};
  static const std::array<MobEffectInstance, 1> kLongPoison{
      {MobEffectInstance{MobEffectId::Poison, 1800, 0}}};
  static const std::array<MobEffectInstance, 1> kStrongPoison{
      {MobEffectInstance{MobEffectId::Poison, 432, 1}}};
  static const std::array<MobEffectInstance, 1> kRegeneration{
      {MobEffectInstance{MobEffectId::Regeneration, 900, 0}}};
  static const std::array<MobEffectInstance, 1> kLongRegeneration{
      {MobEffectInstance{MobEffectId::Regeneration, 1800, 0}}};
  static const std::array<MobEffectInstance, 1> kStrongRegeneration{
      {MobEffectInstance{MobEffectId::Regeneration, 450, 1}}};
  static const std::array<MobEffectInstance, 1> kStrength{
      {MobEffectInstance{MobEffectId::Strength, 3600, 0}}};
  static const std::array<MobEffectInstance, 1> kLongStrength{
      {MobEffectInstance{MobEffectId::Strength, 9600, 0}}};
  static const std::array<MobEffectInstance, 1> kStrongStrength{
      {MobEffectInstance{MobEffectId::Strength, 1800, 1}}};
  static const std::array<MobEffectInstance, 1> kWeakness{
      {MobEffectInstance{MobEffectId::Weakness, 1800, 0}}};
  static const std::array<MobEffectInstance, 1> kLongWeakness{
      {MobEffectInstance{MobEffectId::Weakness, 4800, 0}}};
  static const std::array<MobEffectInstance, 1> kLuck{
      {MobEffectInstance{MobEffectId::Luck, 6000, 0}}};
  static const std::array<MobEffectInstance, 1> kSlowFalling{
      {MobEffectInstance{MobEffectId::SlowFalling, 1800, 0}}};
  static const std::array<MobEffectInstance, 1> kLongSlowFalling{
      {MobEffectInstance{MobEffectId::SlowFalling, 4800, 0}}};
  static const std::array<MobEffectInstance, 1> kWindCharged{
      {MobEffectInstance{MobEffectId::WindCharged, 3600, 0}}};
  static const std::array<MobEffectInstance, 1> kWeaving{
      {MobEffectInstance{MobEffectId::Weaving, 3600, 0}}};
  static const std::array<MobEffectInstance, 1> kOozing{
      {MobEffectInstance{MobEffectId::Oozing, 3600, 0}}};
  static const std::array<MobEffectInstance, 1> kInfested{
      {MobEffectInstance{MobEffectId::Infested, 3600, 0}}};

  static const std::vector<PotionDef> kPotions = {
      {0, "minecraft:water", kEmptyEffects},
      {1, "minecraft:mundane", kEmptyEffects},
      {2, "minecraft:thick", kEmptyEffects},
      {3, "minecraft:awkward", kEmptyEffects},
      {4, "minecraft:night_vision", kNightVision},
      {5, "minecraft:long_night_vision", kLongNightVision},
      {6, "minecraft:invisibility", kInvisibility},
      {7, "minecraft:long_invisibility", kLongInvisibility},
      {8, "minecraft:leaping", kLeaping},
      {9, "minecraft:long_leaping", kLongLeaping},
      {10, "minecraft:strong_leaping", kStrongLeaping},
      {11, "minecraft:fire_resistance", kFireResistance},
      {12, "minecraft:long_fire_resistance", kLongFireResistance},
      {13, "minecraft:swiftness", kSwiftness},
      {14, "minecraft:long_swiftness", kLongSwiftness},
      {15, "minecraft:strong_swiftness", kStrongSwiftness},
      {16, "minecraft:slowness", kSlowness},
      {17, "minecraft:long_slowness", kLongSlowness},
      {18, "minecraft:strong_slowness", kStrongSlowness},
      {19, "minecraft:turtle_master", kTurtleMaster},
      {20, "minecraft:long_turtle_master", kLongTurtleMaster},
      {21, "minecraft:strong_turtle_master", kStrongTurtleMaster},
      {22, "minecraft:water_breathing", kWaterBreathing},
      {23, "minecraft:long_water_breathing", kLongWaterBreathing},
      {24, "minecraft:healing", kHealing},
      {25, "minecraft:strong_healing", kStrongHealing},
      {26, "minecraft:harming", kHarming},
      {27, "minecraft:strong_harming", kStrongHarming},
      {28, "minecraft:poison", kPoison},
      {29, "minecraft:long_poison", kLongPoison},
      {30, "minecraft:strong_poison", kStrongPoison},
      {31, "minecraft:regeneration", kRegeneration},
      {32, "minecraft:long_regeneration", kLongRegeneration},
      {33, "minecraft:strong_regeneration", kStrongRegeneration},
      {34, "minecraft:strength", kStrength},
      {35, "minecraft:long_strength", kLongStrength},
      {36, "minecraft:strong_strength", kStrongStrength},
      {37, "minecraft:weakness", kWeakness},
      {38, "minecraft:long_weakness", kLongWeakness},
      {39, "minecraft:luck", kLuck},
      {40, "minecraft:slow_falling", kSlowFalling},
      {41, "minecraft:long_slow_falling", kLongSlowFalling},
      {42, "minecraft:wind_charged", kWindCharged},
      {43, "minecraft:weaving", kWeaving},
      {44, "minecraft:oozing", kOozing},
      {45, "minecraft:infested", kInfested},
  };
  return kPotions;
}

std::string canonicalPotionId(std::string_view name) {
  if (name.empty())
    return {};
  if (name.find(':') != std::string_view::npos)
    return std::string(name);
  return std::string("minecraft:") + std::string(name);
}

} // namespace

std::span<const PotionDef> allPotions() {
  const auto &potions = buildPotionRegistry();
  return std::span<const PotionDef>(potions.data(), potions.size());
}

const PotionDef *potionByRegistryId(int id) {
  const auto &potions = buildPotionRegistry();
  if (id < 0 || static_cast<std::size_t>(id) >= potions.size())
    return nullptr;
  return &potions[static_cast<std::size_t>(id)];
}

const PotionDef *potionByName(std::string_view name) {
  if (name.empty())
    return nullptr;
  static const phmap::flat_hash_map<std::string_view, const PotionDef *,
                                    AnkerlStringHash>
      kByName = [] {
        const auto &potions = buildPotionRegistry();
        phmap::flat_hash_map<std::string_view, const PotionDef *,
                              AnkerlStringHash>
            m;
        m.reserve(potions.size() * 2);
        for (const PotionDef &def : potions) {
          m.emplace(def.name, &def);
          if (def.name.rfind("minecraft:", 0) == 0)
            m.emplace(def.name.substr(10), &def);
        }
        return m;
      }();
  const auto it = kByName.find(name);
  return it == kByName.end() ? nullptr : it->second;
}

ItemStack makePotionStack(std::string_view itemId, std::string_view potionId,
                          int count) {
  ItemStack stack = itemStack(std::string(itemId), count);
  if (stack.empty())
    return stack;
  ItemComponentData comp;
  PotionContentsData pc;
  if (const PotionDef *def = potionByName(potionId)) {
    pc.potionId = std::string(def->name);
  } else {
    pc.potionId = canonicalPotionId(potionId);
  }
  comp.set<ComponentId::PotionContents>(std::move(pc));
  return withItemComponents(std::move(stack), std::move(comp));
}

} // namespace tuff
