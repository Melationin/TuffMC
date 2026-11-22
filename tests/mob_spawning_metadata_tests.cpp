#include "redstone/world/level/engine.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/entity/mob_category.hpp"
#include "redstone/world/level/spawning/natural_spawner.hpp"
#include "redstone/world/level/spawning/spawn_placement.hpp"
#include "redstone/core/nbt.hpp"
#include "redstone/world/chunk/storage.hpp"
#include "redstone/world/levelgen/worldgen.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace redstone;
using namespace redstone::worldgen;

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

const EntityType &requireEntityType(const char *name) {
  const EntityType *type = entityType(name);
  require(type != nullptr, std::string("missing entity type: ") + name);
  return *type;
}

// ===========================================================================
// M-01：MobCategory 8 分类表
// ===========================================================================
void testMobCategoryTable() {
  require(kMobCategories.size() == 8, "MobCategory must have exactly 8 entries");
  require(kMobCategoryCount == 8, "kMobCategoryCount must be 8");

  const std::array<const char *, 8> names = {
      "monster", "creature", "ambient", "axolotls",
      "underground_water_creature", "water_creature", "water_ambient", "misc"};
  const std::array<int, 8> maxValues = {70, 10, 15, 5, 5, 5, 20, -1};
  const std::array<bool, 8> friendly = {false, true, true, true,
                                        true,  true, true, true};
  const std::array<bool, 8> persistent = {false, true, false, false,
                                          false, false, false, true};
  const std::array<int, 8> despawnWithWaterAmbient = {
      128, 128, 128, 128, 128, 128, 64, 128};

  for (std::size_t i = 0; i < kMobCategories.size(); ++i) {
    const MobCategory category = kMobCategories[i];
    const std::string label = names[i];
    require(mobCategoryIndex(category) == i, label + ": index mismatch");
    require(mobCategoryName(category) == names[i],
            label + ": MobCategory.name mismatch");
    const MobCategorySettings &settings = mobCategorySettings(category);
    require(settings.maxInstancesPerChunk == maxValues[i],
            label + ": getMaxInstancesPerChunk mismatch");
    require(settings.friendly == friendly[i], label + ": isFriendly mismatch");
    require(settings.persistent == persistent[i],
            label + ": isPersistent mismatch");
    require(settings.despawnDistance == despawnWithWaterAmbient[i],
            label + ": getDespawnDistance mismatch");
    require(settings.noDespawnDistance == 32,
            label + ": getNoDespawnDistance must be 32");
    require(mobCategoryFromName(names[i]).has_value() &&
                *mobCategoryFromName(names[i]) == category,
            label + ": name roundtrip failed");
  }
  require(!mobCategoryFromName("MONSTER").has_value(),
          "category names are lower-case only");
  require(!mobCategoryFromName("water_creature ").has_value(),
          "category names are exact");
  require(kMobSpawnMagicNumber == 289,
          "NaturalSpawner.MAGIC_NUMBER must be 17*17");

  // NaturalSpawner.SpawnState.canSpawnForCategoryGlobal
  require(mobCategoryWithinGlobalCap(MobCategory::Monster, 69, 289),
          "69/70 monsters in 289 chunks must still spawn");
  require(!mobCategoryWithinGlobalCap(MobCategory::Monster, 70, 289),
          "70/70 monsters in 289 chunks must not spawn");
  require(mobCategoryWithinGlobalCap(MobCategory::Monster, 279, 289 * 4),
          "280 cap must allow the 280th monster");
  require(!mobCategoryWithinGlobalCap(MobCategory::Monster, 280, 289 * 4),
          "280 cap must reject the 281st monster");
  require(!mobCategoryWithinGlobalCap(MobCategory::Creature, 0, 10),
          "10 chunks only allow 0 creatures");
  require(mobCategoryWithinGlobalCap(MobCategory::WaterAmbient, 19, 289),
          "water_ambient cap is 20 per 289 chunks");
  require(!mobCategoryWithinGlobalCap(MobCategory::WaterAmbient, 20, 289),
          "water_ambient cap is 20 per 289 chunks (reject 21st)");
  require(!mobCategoryWithinGlobalCap(MobCategory::Misc, 0, 289),
          "MISC max is -1 and never spawns");
}

// ===========================================================================
// M-02：EntityType 元数据
// ===========================================================================
void testEntityTypeMetadata() {
  const auto &registry = entityRegistry();
  require(registry.size() == 157, "26.1 entity registry must hold 157 types");
  for (std::size_t i = 0; i < registry.size(); ++i) {
    require(registry[i].protocolId == static_cast<int>(i),
            registry[i].name + ": protocol id must match registry index");
  }

  // category
  require(requireEntityType("minecraft:zombie").category == MobCategory::Monster,
          "zombie is MONSTER");
  require(requireEntityType("minecraft:pig").category == MobCategory::Creature,
          "pig is CREATURE");
  require(requireEntityType("minecraft:bat").category == MobCategory::Ambient,
          "bat is AMBIENT");
  require(requireEntityType("minecraft:axolotl").category ==
              MobCategory::Axolotls,
          "axolotl is AXOLOTLS");
  require(requireEntityType("minecraft:glow_squid").category ==
              MobCategory::UndergroundWaterCreature,
          "glow_squid is UNDERGROUND_WATER_CREATURE");
  require(requireEntityType("minecraft:squid").category ==
              MobCategory::WaterCreature,
          "squid is WATER_CREATURE");
  require(requireEntityType("minecraft:cod").category ==
              MobCategory::WaterAmbient,
          "cod is WATER_AMBIENT");
  require(requireEntityType("minecraft:item").category == MobCategory::Misc,
          "item is MISC");

  // canSpawnFarFromPlayer：默认 category == CREATURE || MISC，另有 pillager/shulker 显式置真
  require(requireEntityType("minecraft:pig").canSpawnFarFromPlayer,
          "CREATURE defaults to canSpawnFarFromPlayer");
  require(requireEntityType("minecraft:item").canSpawnFarFromPlayer,
          "MISC defaults to canSpawnFarFromPlayer");
  require(!requireEntityType("minecraft:zombie").canSpawnFarFromPlayer,
          "MONSTER defaults to !canSpawnFarFromPlayer");
  require(requireEntityType("minecraft:pillager").canSpawnFarFromPlayer,
          "pillager explicitly calls canSpawnFarFromPlayer()");
  require(requireEntityType("minecraft:shulker").canSpawnFarFromPlayer,
          "shulker explicitly calls canSpawnFarFromPlayer()");
  require(!requireEntityType("minecraft:zombified_piglin").canSpawnFarFromPlayer,
          "zombified_piglin keeps the MONSTER default");

  // allowedInPeaceful：Builder 默认 true，notInPeaceful() 置 false
  require(!requireEntityType("minecraft:zombie").allowedInPeaceful,
          "zombie uses notInPeaceful()");
  require(!requireEntityType("minecraft:creeper").allowedInPeaceful,
          "creeper uses notInPeaceful()");
  require(requireEntityType("minecraft:piglin").allowedInPeaceful,
          "piglin does not call notInPeaceful() in 26.1");
  require(requireEntityType("minecraft:pig").allowedInPeaceful,
          "pig is allowed in peaceful");
  require(requireEntityType("minecraft:iron_golem").allowedInPeaceful,
          "iron_golem is allowed in peaceful");

  // immuneTo（26.1 只有 6 个实体登记了免疫方块）
  const EntityType &fox = requireEntityType("minecraft:fox");
  require(fox.immuneTo.size() == 1 &&
              fox.isImmuneToBlock("minecraft:sweet_berry_bush"),
          "fox is immune to sweet_berry_bush");
  require(!fox.isImmuneToBlock("sweet_berry_bush "),
          "immuneTo matching is exact");
  require(requireEntityType("minecraft:polar_bear").isImmuneToBlock(
              "minecraft:powder_snow"),
          "polar_bear is immune to powder_snow");
  require(requireEntityType("minecraft:snow_golem").isImmuneToBlock(
              "minecraft:powder_snow"),
          "snow_golem is immune to powder_snow");
  require(requireEntityType("minecraft:stray").isImmuneToBlock(
              "minecraft:powder_snow"),
          "stray is immune to powder_snow");
  require(requireEntityType("minecraft:wither").isImmuneToBlock(
              "minecraft:wither_rose"),
          "wither is immune to wither_rose");
  require(requireEntityType("minecraft:wither_skeleton").isImmuneToBlock(
              "minecraft:wither_rose"),
          "wither_skeleton is immune to wither_rose");
  require(requireEntityType("minecraft:zombie").immuneTo.empty(),
          "zombie has no immuneTo blocks");
  require(requireEntityType("minecraft:zombie").isImmuneToBlock(
              "minecraft:powder_snow") == false,
          "zombie is not immune to powder_snow");

  // fireImmune 与既有的 11 字段位置聚合初始化保持一致（回归守卫）
  require(requireEntityType("minecraft:blaze").fireImmune, "blaze is fireImmune");
  require(requireEntityType("minecraft:strider").fireImmune,
          "strider is fireImmune");
  require(!requireEntityType("minecraft:zombie").fireImmune,
          "zombie is not fireImmune");

  // 分类计数（与 EntityType.java 的 Builder 调用统计一致）
  std::array<int, kMobCategoryCount> counts{};
  for (const EntityType &type : registry)
    ++counts[mobCategoryIndex(type.category)];
  require(counts[mobCategoryIndex(MobCategory::Monster)] == 44,
          "MONSTER count mismatch");
  require(counts[mobCategoryIndex(MobCategory::Creature)] == 31,
          "CREATURE count mismatch");
  require(counts[mobCategoryIndex(MobCategory::Ambient)] == 1,
          "AMBIENT count mismatch");
  require(counts[mobCategoryIndex(MobCategory::Axolotls)] == 1,
          "AXOLOTLS count mismatch");
  require(counts[mobCategoryIndex(MobCategory::UndergroundWaterCreature)] == 1,
          "UNDERGROUND_WATER_CREATURE count mismatch");
  require(counts[mobCategoryIndex(MobCategory::WaterCreature)] == 3,
          "WATER_CREATURE count mismatch");
  require(counts[mobCategoryIndex(MobCategory::WaterAmbient)] == 4,
          "WATER_AMBIENT count mismatch");
  require(counts[mobCategoryIndex(MobCategory::Misc)] == 72,
          "MISC count mismatch");

  // 名称查询与协议 id 查询一致
  const EntityType *byName = entityType("zombie");
  const EntityType *byId = entityTypeByProtocolId(150);
  require(byName != nullptr && byId != nullptr && byName == byId,
          "entityType(name) and entityTypeByProtocolId must agree for zombie");
}

// ===========================================================================
// M-02：WorldgenRegistries 群系 / 结构刷怪表
// ===========================================================================
const MobSpawnerData *findSpawner(const std::vector<MobSpawnerData> &list,
                                  std::string_view entityType) {
  for (const MobSpawnerData &entry : list) {
    if (entry.entityType == entityType)
      return &entry;
  }
  return nullptr;
}

void requireSpawner(const std::vector<MobSpawnerData> &list,
                    std::string_view entityType, int weight, int minCount,
                    int maxCount, const std::string &label) {
  const MobSpawnerData *entry = findSpawner(list, entityType);
  require(entry != nullptr, label + ": missing spawner " +
                                std::string(entityType));
  require(entry->weight == weight,
          label + ": weight mismatch for " + std::string(entityType));
  require(entry->minCount == minCount,
          label + ": minCount mismatch for " + std::string(entityType));
  require(entry->maxCount == maxCount,
          label + ": maxCount mismatch for " + std::string(entityType));
}

void testWorldgenSpawnTables(const std::filesystem::path &worldgenDir) {
  const WorldgenRegistries registry =
      WorldgenRegistries::loadFromDirectory(worldgenDir);

  // --- plains ---
  const BiomeSpawnSettings *plains =
      registry.findBiomeSpawnSettings("minecraft:plains");
  require(plains != nullptr, "plains spawn settings missing");
  require(std::fabs(plains->creatureSpawnProbability - 0.1f) < 1e-6f,
          "plains creature_spawn_probability defaults to 0.1");
  require(plains->spawnCosts.empty(), "plains has no spawn_costs");
  requireSpawner(plains->spawns(MobCategory::Creature), "minecraft:sheep", 12,
                 4, 4, "plains.creature");
  requireSpawner(plains->spawns(MobCategory::Creature), "minecraft:cow", 8, 4,
                 4, "plains.creature");
  requireSpawner(plains->spawns(MobCategory::Creature), "minecraft:horse", 5,
                 2, 6, "plains.creature");
  requireSpawner(plains->spawns(MobCategory::Monster), "minecraft:spider", 100, 4,
                 4, "plains.monster");
  requireSpawner(plains->spawns(MobCategory::Monster), "minecraft:zombie", 90, 4,
                 4, "plains.monster");
  requireSpawner(plains->spawns(MobCategory::Ambient), "minecraft:bat", 10, 8,
                 8, "plains.ambient");
  requireSpawner(plains->spawns(MobCategory::UndergroundWaterCreature),
                 "minecraft:glow_squid", 10, 4, 6,
                 "plains.underground_water_creature");
  require(plains->spawns(MobCategory::WaterCreature).empty(),
          "plains has no water_creature spawners");
  require(plains->spawns(MobCategory::WaterAmbient).empty(),
          "plains has no water_ambient spawners");
  require(plains->spawns(MobCategory::Axolotls).empty(),
          "plains has no axolotls spawners");
  require(plains->spawns(MobCategory::Misc).empty(),
          "plains has no misc spawners");
  require(plains->spawns(MobCategory::Creature).size() == 6,
          "plains lists 6 creature spawners");

  // --- soul_sand_valley：spawn_costs 与 creature 群 ---
  const BiomeSpawnSettings *soulSandValley =
      registry.findBiomeSpawnSettings("minecraft:soul_sand_valley");
  require(soulSandValley != nullptr, "soul_sand_valley missing");
  require(soulSandValley->spawnCosts.size() == 4,
          "soul_sand_valley must expose 4 spawn costs");
  const MobSpawnCost *endermanCost =
      soulSandValley->spawnCost("minecraft:enderman");
  require(endermanCost != nullptr, "soul_sand_valley enderman cost missing");
  require(std::fabs(endermanCost->charge - 0.7) < 1e-9,
          "soul_sand_valley enderman charge");
  require(std::fabs(endermanCost->energyBudget - 0.15) < 1e-9,
          "soul_sand_valley enderman energy_budget");
  require(soulSandValley->spawnCost("minecraft:ghast") != nullptr,
          "soul_sand_valley ghast cost missing");
  require(soulSandValley->spawnCost("minecraft:skeleton") != nullptr,
          "soul_sand_valley skeleton cost missing");
  require(soulSandValley->spawnCost("minecraft:strider") != nullptr,
          "soul_sand_valley strider cost missing");
  require(soulSandValley->spawnCost("minecraft:pig") == nullptr,
          "soul_sand_valley has no pig cost");
  requireSpawner(soulSandValley->spawns(MobCategory::Monster),
                 "minecraft:ghast", 50, 4, 4, "soul_sand_valley.monster");
  requireSpawner(soulSandValley->spawns(MobCategory::Monster),
                 "minecraft:skeleton", 20, 5, 5, "soul_sand_valley.monster");
  requireSpawner(soulSandValley->spawns(MobCategory::Creature),
                 "minecraft:strider", 60, 1, 2, "soul_sand_valley.creature");

  // --- mushroom_fields：monster 为空、creature 只有 mooshroom ---
  const BiomeSpawnSettings *mushroomFields =
      registry.findBiomeSpawnSettings("mushroom_fields");
  require(mushroomFields != nullptr, "mushroom_fields missing");
  require(mushroomFields->spawns(MobCategory::Monster).empty(),
          "mushroom_fields has no monsters");
  requireSpawner(mushroomFields->spawns(MobCategory::Creature),
                 "minecraft:mooshroom", 8, 4, 8, "mushroom_fields.creature");

  // --- 显式 creature_spawn_probability 的群系 ---
  const BiomeSpawnSettings *snowyPlains =
      registry.findBiomeSpawnSettings("minecraft:snowy_plains");
  require(snowyPlains != nullptr, "snowy_plains missing");
  require(std::fabs(snowyPlains->creatureSpawnProbability - 0.07f) < 1e-6f,
          "snowy_plains creature_spawn_probability must be 0.07");
  const BiomeSpawnSettings *badlands =
      registry.findBiomeSpawnSettings("minecraft:badlands");
  require(badlands != nullptr, "badlands missing");
  require(std::fabs(badlands->creatureSpawnProbability - 0.03f) < 1e-6f,
          "badlands creature_spawn_probability must be 0.03");

  // --- 按稠密 biome id 查询 ---
  const std::uint16_t plainsId = registry.findBiomeId("minecraft:plains");
  require(plainsId != WorldgenRegistries::kInvalidBiomeId,
          "plains biome id must be registered");
  require(registry.biomeSpawnSettingsById(plainsId) != nullptr,
          "biomeSpawnSettingsById must resolve plains");
  require(registry.biomeSpawnSettingsById(plainsId) == plains,
          "biomeSpawnSettingsById must agree with name lookup");
  require(registry.biomeSpawnSettingsById(0xFFFFu) == nullptr,
          "out-of-range biome id must resolve to nullptr");

  // --- 结构 spawn_overrides ---
  const StructureSpawnSettings *swampHut =
      registry.findStructureSpawnSettings("minecraft:swamp_hut");
  require(swampHut != nullptr, "swamp_hut spawn overrides missing");
  const StructureSpawnOverride *swampHutMonster =
      swampHut->overrideFor(MobCategory::Monster);
  require(swampHutMonster != nullptr, "swamp_hut must override monsters");
  require(swampHutMonster->boundingBox == StructureSpawnBoundingBox::Piece,
          "swamp_hut uses piece bounding box");
  requireSpawner(swampHutMonster->spawns, "minecraft:witch", 1, 1, 1,
                 "swamp_hut.monster");
  const StructureSpawnOverride *swampHutCreature =
      swampHut->overrideFor(MobCategory::Creature);
  require(swampHutCreature != nullptr, "swamp_hut must override creatures");
  requireSpawner(swampHutCreature->spawns, "minecraft:cat", 1, 1, 1,
                 "swamp_hut.creature");
  require(swampHut->overrideFor(MobCategory::WaterCreature) == nullptr,
          "swamp_hut does not override water_creature");

  const StructureSpawnSettings *fortress =
      registry.findStructureSpawnSettings("minecraft:fortress");
  require(fortress != nullptr, "fortress spawn overrides missing");
  const StructureSpawnOverride *fortressMonster =
      fortress->overrideFor(MobCategory::Monster);
  require(fortressMonster != nullptr && fortressMonster->spawns.size() == 5,
          "fortress monster override lists 5 spawners");
  requireSpawner(fortressMonster->spawns, "minecraft:blaze", 10, 2, 3,
                 "fortress.monster");
  requireSpawner(fortressMonster->spawns, "minecraft:wither_skeleton", 8, 5, 5,
                 "fortress.monster");
  requireSpawner(fortressMonster->spawns, "minecraft:magma_cube", 3, 4, 4,
                 "fortress.monster");

  const StructureSpawnSettings *monument =
      registry.findStructureSpawnSettings("minecraft:monument");
  require(monument != nullptr, "monument spawn overrides missing");
  const StructureSpawnOverride *monumentMonster =
      monument->overrideFor(MobCategory::Monster);
  require(monumentMonster != nullptr, "monument must override monsters");
  require(monumentMonster->boundingBox == StructureSpawnBoundingBox::Structure,
          "monument uses full (STRUCTURE) bounding box");
  requireSpawner(monumentMonster->spawns, "minecraft:guardian", 1, 2, 4,
                 "monument.monster");
  const StructureSpawnOverride *monumentAxolotls =
      monument->overrideFor(MobCategory::Axolotls);
  require(monumentAxolotls != nullptr && monumentAxolotls->spawns.empty(),
          "monument explicitly blocks axolotls");

  const StructureSpawnSettings *ancientCity =
      registry.findStructureSpawnSettings("minecraft:ancient_city");
  require(ancientCity != nullptr, "ancient_city spawn overrides missing");
  for (const MobCategory category : kMobCategories) {
    const StructureSpawnOverride *override =
        ancientCity->overrideFor(category);
    require(override != nullptr,
            std::string("ancient_city must override every category: ") +
                std::string(mobCategoryName(category)));
    require(override->spawns.empty(),
            std::string("ancient_city must block spawning for ") +
                std::string(mobCategoryName(category)));
    require(override->boundingBox == StructureSpawnBoundingBox::Structure,
            "ancient_city uses full bounding box");
  }

  const StructureSpawnSettings *trialChambers =
      registry.findStructureSpawnSettings("minecraft:trial_chambers");
  require(trialChambers != nullptr, "trial_chambers spawn overrides missing");
  require(trialChambers->overrideFor(MobCategory::Monster) != nullptr &&
              trialChambers->overrideFor(MobCategory::Monster)->spawns.empty(),
          "trial_chambers blocks monsters");

  const StructureSpawnSettings *mansion =
      registry.findStructureSpawnSettings("minecraft:mansion");
  require(mansion != nullptr, "mansion spawn overrides missing");
  for (const MobCategory category : kMobCategories) {
    require(mansion->overrideFor(category) == nullptr,
            "mansion has no spawn overrides and falls back to the biome table");
  }
  require(registry.findStructureSpawnSettings("minecraft:does_not_exist") ==
              nullptr,
          "unknown structure must resolve to nullptr");
  require(registry.findBiomeSpawnSettings("minecraft:does_not_exist") == nullptr,
          "unknown biome must resolve to nullptr");
  require(registry.biomeSpawnSettings().size() == registry.biomeCount(),
          "every registered biome must expose spawn settings");
}


// ===========================================================================
// M-03：GameRules 读写（game_rules.dat + 旧存档 level.dat 回退）
// ===========================================================================
nbt::Tag makeByteTag(std::int8_t value) {
  nbt::Tag tag;
  tag.type = 1;
  tag.number = value;
  return tag;
}

nbt::Tag makeIntTag(std::int32_t value) {
  nbt::Tag tag;
  tag.type = 3;
  tag.number = value;
  return tag;
}

nbt::Tag makeStringTag(std::string value) {
  nbt::Tag tag;
  tag.type = 8;
  tag.text = std::move(value);
  return tag;
}

nbt::Tag makeCompoundTag() {
  nbt::Tag tag;
  tag.type = 10;
  return tag;
}

void setField(nbt::Tag &parent, const std::string &key, nbt::Tag value) {
  if (!parent.compound.contains(key))
    parent.compoundOrder.push_back(key);
  parent.compound[key] = std::move(value);
}

std::vector<std::uint8_t> readAllBytes(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  require(in.good(), "cannot open " + path.string());
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

void writeAllBytes(const std::filesystem::path &path,
                   const std::vector<std::uint8_t> &bytes) {
  std::ofstream out(path, std::ios::binary);
  require(out.good(), "cannot create " + path.string());
  out.write(reinterpret_cast<const char *>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  require(out.good(), "cannot write " + path.string());
}

void testGameRulesPersistence() {
  const std::filesystem::path scratch =
      std::filesystem::temp_directory_path() /
      "redstone-mob-spawning-metadata-scratch";
  std::error_code ignored;
  std::filesystem::remove_all(scratch, ignored);
  std::filesystem::create_directories(scratch / "data" / "minecraft");
  const std::filesystem::path path = gameRulesPath(scratch);
  require(path == scratch / "data" / "minecraft" / "game_rules.dat",
          "gameRulesPath must be data/minecraft/game_rules.dat");

  // 文件缺失 -> 原版默认值
  const WorldGameRules defaults = loadWorldGameRules(path);
  require(defaults.spawnMobs, "default minecraft:spawn_mobs is true");
  require(defaults.spawnMonsters, "default minecraft:spawn_monsters is true");
  require(defaults.randomTickSpeed == 3, "default random_tick_speed is 3");

  // 预置一份含未知规则键与未知顶层字段的 SavedData
  nbt::RootTag root;
  root.value = makeCompoundTag();
  setField(root.value, "DataVersion", makeIntTag(4786));
  nbt::Tag data = makeCompoundTag();
  setField(data, "minecraft:spawn_mobs", makeByteTag(1));
  setField(data, "minecraft:spawn_monsters", makeByteTag(1));
  setField(data, "minecraft:keep_inventory", makeByteTag(1));
  setField(root.value, "data", std::move(data));
  setField(root.value, "UnknownTopLevel", makeStringTag("keep-me"));
  writeAllBytes(path, nbt::compress(nbt::writeRoot(root), 31));

  WorldGameRules rules = loadWorldGameRules(path);
  require(rules.spawnMobs, "spawn_mobs read from game_rules.dat");
  require(rules.spawnMonsters, "spawn_monsters read from game_rules.dat");

  rules.spawnMobs = false;
  rules.spawnMonsters = false;
  rules.randomTickSpeed = 7;
  saveWorldGameRules(scratch, rules);

  const nbt::RootTag saved = nbt::parseRoot(nbt::decompress(readAllBytes(path), 31));
  require(saved.value.get("DataVersion") != nullptr &&
              saved.value.get("DataVersion")->number == 4786,
          "game_rules DataVersion must stay 4786");
  const nbt::Tag *savedData = saved.value.get("data");
  require(savedData != nullptr && savedData->type == 10,
          "game_rules must keep a data compound");
  require(savedData->get("minecraft:spawn_mobs") != nullptr &&
              savedData->get("minecraft:spawn_mobs")->number == 0,
          "minecraft:spawn_mobs must be written as 0");
  require(savedData->get("minecraft:spawn_monsters") != nullptr &&
              savedData->get("minecraft:spawn_monsters")->number == 0,
          "minecraft:spawn_monsters must be written as 0");
  require(savedData->get("minecraft:random_tick_speed") != nullptr &&
              savedData->get("minecraft:random_tick_speed")->number == 7,
          "minecraft:random_tick_speed must be written");
  require(savedData->get("minecraft:keep_inventory") != nullptr &&
              savedData->get("minecraft:keep_inventory")->number == 1,
          "unmodelled rule keys must be preserved verbatim");
  require(saved.value.get("UnknownTopLevel") != nullptr &&
              saved.value.get("UnknownTopLevel")->text == "keep-me",
          "unknown SavedData top-level fields must be preserved");

  const WorldGameRules reloaded = loadWorldGameRules(path);
  require(!reloaded.spawnMobs, "spawn_mobs roundtrip");
  require(!reloaded.spawnMonsters, "spawn_monsters roundtrip");
  require(reloaded.randomTickSpeed == 7, "random_tick_speed roundtrip");

  std::filesystem::remove_all(scratch, ignored);
}

void testLegacyGameRules() {
  // GameRuleRegistryFix 的旧键名（level.dat Data.GameRules，字符串取值）
  nbt::RootTag legacy;
  legacy.value = makeCompoundTag();
  nbt::Tag data = makeCompoundTag();
  nbt::Tag rules = makeCompoundTag();
  setField(rules, "doMobSpawning", makeStringTag("false"));
  setField(rules, "spawnMonsters", makeStringTag("false"));
  setField(rules, "doDaylightCycle", makeStringTag("false"));
  setField(rules, "randomTickSpeed", makeStringTag("5"));
  setField(rules, "someUnknownRule", makeStringTag("true"));
  setField(data, "GameRules", std::move(rules));
  setField(legacy.value, "Data", std::move(data));

  const WorldGameRules migrated = loadWorldGameRulesFromLevel(legacy);
  require(!migrated.spawnMobs,
          "doMobSpawning=false must map to minecraft:spawn_mobs=false");
  require(!migrated.spawnMonsters,
          "spawnMonsters=false must map to minecraft:spawn_monsters=false");
  require(!migrated.advanceTime,
          "doDaylightCycle=false must map to minecraft:advance_time=false");
  require(migrated.randomTickSpeed == 5, "randomTickSpeed string must be parsed");
  require(migrated.tntExplodes, "unset rules keep vanilla defaults");

  // filefix 之后但仍未抽取到 SavedData 的内联形态（命名空间键 + 字节取值）
  nbt::RootTag modern;
  modern.value = makeCompoundTag();
  nbt::Tag modernData = makeCompoundTag();
  nbt::Tag inlineRules = makeCompoundTag();
  setField(inlineRules, "minecraft:spawn_mobs", makeByteTag(0));
  setField(inlineRules, "minecraft:spawn_monsters", makeByteTag(1));
  setField(modernData, "game_rules", std::move(inlineRules));
  setField(modern.value, "Data", std::move(modernData));

  const WorldGameRules modernRules = loadWorldGameRulesFromLevel(modern);
  require(!modernRules.spawnMobs, "inline minecraft:spawn_mobs=false is read");
  require(modernRules.spawnMonsters, "inline minecraft:spawn_monsters=true is read");

  // 两参重载：文件存在时以文件为准，缺失时回退到 level.dat
  const std::filesystem::path missing =
      std::filesystem::temp_directory_path() /
      "redstone-mob-spawning-metadata-missing-game_rules.dat";
  std::error_code ignored;
  std::filesystem::remove(missing, ignored);
  require(!loadWorldGameRules(missing, legacy).spawnMobs,
          "missing game_rules.dat falls back to the inline level.dat rules");

  // 非 compound 或类型非法时必须显式报错，不能静默当默认值
  bool threw = false;
  nbt::RootTag broken;
  broken.value = makeCompoundTag();
  nbt::Tag brokenData = makeCompoundTag();
  nbt::Tag brokenRules = makeCompoundTag();
  setField(brokenRules, "doMobSpawning", makeIntTag(2));
  setField(brokenData, "GameRules", std::move(brokenRules));
  setField(broken.value, "Data", std::move(brokenData));
  try {
    (void)loadWorldGameRulesFromLevel(broken);
  } catch (const nbt::Error &) {
    threw = true;
  }
  require(threw, "invalid legacy rule value must raise nbt::Error");
}

void testDimensionMonsterSettings() {
  const DimensionTypeSpec &overworld = overworldDimensionType();
  require(overworld.monsterSettings.monsterSpawnLightTest.uniform,
          "overworld monster_spawn_light_level is UniformInt(0, 7)");
  require(overworld.monsterSettings.monsterSpawnLightTest.minInclusive == 0 &&
              overworld.monsterSettings.monsterSpawnLightTest.maxInclusive == 7,
          "overworld light test is 0..7");
  require(overworld.monsterSettings.monsterSpawnBlockLightLimit == 0,
          "overworld monster_spawn_block_light_limit is 0");

  const DimensionTypeSpec &nether = netherDimensionType();
  require(!nether.monsterSettings.monsterSpawnLightTest.uniform,
          "nether monster_spawn_light_level is ConstantInt(7)");
  require(nether.monsterSettings.monsterSpawnLightTest.maxValue() == 7,
          "nether light test is 7");
  require(nether.monsterSettings.monsterSpawnBlockLightLimit == 15,
          "nether monster_spawn_block_light_limit is 15");

  const DimensionTypeSpec &end = endDimensionType();
  require(!end.monsterSettings.monsterSpawnLightTest.uniform,
          "end monster_spawn_light_level is ConstantInt(15)");
  require(end.monsterSettings.monsterSpawnLightTest.maxValue() == 15,
          "end light test is 15");
  require(end.monsterSettings.monsterSpawnBlockLightLimit == 0,
          "end monster_spawn_block_light_limit is 0");

  const DimensionTypeSpec &caves = overworldCavesDimensionType();
  require(caves.monsterSettings.monsterSpawnLightTest.uniform &&
              caves.monsterSettings.monsterSpawnLightTest.maxInclusive == 7,
          "overworld_caves light test is UniformInt(0, 7)");
  require(caves.monsterSettings.monsterSpawnBlockLightLimit == 0,
          "overworld_caves monster_spawn_block_light_limit is 0");

  // by-value 查询路径同样带上 MonsterSettings
  const auto found = findBuiltinDimensionType("minecraft:the_nether");
  require(found.has_value() &&
              found->monsterSettings.monsterSpawnBlockLightLimit == 15,
          "findBuiltinDimensionType must carry MonsterSettings");
  validateDimensionType(overworld);

  Random random(20260101);
  std::set<int> sampled;
  for (int i = 0; i < 2000; ++i) {
    const int value = overworld.monsterSettings.monsterSpawnLightTest.sample(random);
    require(value >= 0 && value <= 7, "UniformInt(0, 7) sample out of range");
    sampled.insert(value);
  }
  require(sampled.size() == 8, "UniformInt(0, 7) must cover every value");
  for (int i = 0; i < 100; ++i) {
    require(nether.monsterSettings.monsterSpawnLightTest.sample(random) == 7,
            "ConstantInt(7) sample must be 7");
    require(end.monsterSettings.monsterSpawnLightTest.sample(random) == 15,
            "ConstantInt(15) sample must be 15");
  }
}

// ===========================================================================
// M-04：玩家视图、spawnableChunkCount 与候选区块
// ===========================================================================
bool containsChunk(const std::vector<std::pair<int, int>> &chunks, int x, int z) {
  return std::find(chunks.begin(), chunks.end(), std::pair<int, int>{x, z}) !=
         chunks.end();
}

void testSpawnCandidateChunks() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  world.loadChunk(8, 0);
  require(world.spawnableChunkCount() == 0,
          "no players means no spawnable chunks");
  require(world.collectSpawningChunks().empty(),
          "no players means no candidate chunks");
  require(world.players().empty(), "players() is empty without players");

  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{8.1, 64.0, 8.0}, "player");
  world.addEntity(player);
  require(world.players().size() == 1, "players() lists the player");
  require(world.nonSpectatorPlayers().size() == 1,
          "nonSpectatorPlayers() lists the player");
  require(world.spawnableChunkCount() == 289,
          "one player covers 17x17 = 289 chunks (Chebyshev <= 8)");

  auto chunks = world.collectSpawningChunks();
  // 硬断言：区块 (1, 0) 中心 = (24, 8)，与玩家只差 15.9 格，本可作为候选，
  // 但它没有被 loadChunk 加载；原版 `ChunkMap.collectSpawningChunks` 要求
  // `holder.getTickingChunk() != null`，因此它必须被过滤掉。
  require(!world.isChunkLoaded(1, 0),
          "chunk (1, 0) is deliberately left unloaded by this fixture");
  require(!containsChunk(chunks, 1, 0),
          "unloaded chunks must never be spawn candidates, even when close enough");
  require(containsChunk(chunks, 0, 0), "the player chunk is a candidate");
  // 区块 (8, 0) 中心 = (136, 8)；玩家在 x = 8.1 -> 127.9 格
  require(containsChunk(chunks, 8, 0),
          "127.9 blocks from the chunk center must be included");

  player->position = Vec3{7.9, 64.0, 8.0};
  chunks = world.collectSpawningChunks();
  require(!containsChunk(chunks, 8, 0),
          "128.1 blocks from the chunk center must be excluded");
  require(containsChunk(chunks, 0, 0),
          "the player chunk stays a candidate after moving");

  player->position = Vec3{8.1, 64.0, 8.0};
  const auto before = world.collectSpawningChunks();
  const int beforeCount = world.spawnableChunkCount();

  auto spectator =
      std::make_shared<ServerPlayer>(world, Vec3{1608.0, 64.0, 1608.0}, "spec");
  world.addEntity(spectator);
  spectator->setSpectator(true);
  require(world.players().size() == 2, "players() includes spectators");
  require(world.nonSpectatorPlayers().size() == 1,
          "nonSpectatorPlayers() excludes spectators");
  require(world.spawnableChunkCount() == beforeCount + 289,
          "spectators still contribute to spawnableChunkCount");
  require(world.collectSpawningChunks() == before,
          "spectators never create candidate chunks");

  // 只有旁观者的世界：计数非零、候选为空
  World spectatorOnly(-64, 320);
  spectatorOnly.loadChunk(0, 0);
  auto lone =
      std::make_shared<ServerPlayer>(spectatorOnly, Vec3{8.0, 64.0, 8.0}, "spec");
  spectatorOnly.addEntity(lone);
  lone->setSpectator(true);
  require(spectatorOnly.spawnableChunkCount() == 289,
          "a lone spectator still counts 289 chunks");
  require(spectatorOnly.collectSpawningChunks().empty(),
          "a lone spectator produces no candidate chunk");
  require(spectatorOnly.players().size() == 1,
          "players() keeps the spectator");
  require(spectatorOnly.nonSpectatorPlayers().empty(),
          "nonSpectatorPlayers() drops the spectator");
}

void testLightLayerQueries() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  const Pos pos{5, 64, 5};
  require(!world.rawBrightness(pos).has_value(),
          "no light data: rawBrightness is nullopt");
  require(!world.blockBrightness(pos).has_value(),
          "no light data: blockBrightness is nullopt");
  require(!world.skyBrightness(pos).has_value(),
          "no light data: skyBrightness is nullopt");
  require(world.maxLocalRawBrightness(pos, 0) == 0,
          "no light data: maxLocalRawBrightness reads 0");
  require(world.maxLocalRawBrightness(Pos{30000000, 64, 0}, 0) == 15,
          "outside the world border maxLocalRawBrightness is 15");

  std::array<std::uint8_t, 2048> dark{};
  std::array<std::uint8_t, 2048> fullSky{};
  fullSky.fill(0xFF);
  PersistedLightSection section;
  section.sectionY = 4;
  section.blockLight = dark;
  section.skyLight = fullSky;
  PersistedChunkLight persisted;
  persisted.isLightOn = true;
  persisted.sections.push_back(section);
  world.setChunkPersistedLight(0, 0, std::move(persisted));

  require(world.skyBrightness(pos) == std::optional<int>{15},
          "sky layer must read 15");
  require(world.blockBrightness(pos) == std::optional<int>{0},
          "block layer must read 0");
  require(world.rawBrightness(pos) == std::optional<int>{15},
          "composite brightness is max(block, sky)");
  require(*world.blockBrightness(pos) != *world.rawBrightness(pos),
          "the block-light query must not return the composite value");
  require(world.maxLocalRawBrightness(pos, 11) == 4,
          "skyDarken 11 gives max(0, 15 - 11) = 4");
  require(world.maxLocalRawBrightness(pos, 0) == 15,
          "skyDarken 0 gives 15");
  require(world.maxLocalRawBrightness(pos, 15) == 0,
          "skyDarken 15 gives 0");

  // skyDarken 是可设置/可推进的运行时状态，并参与默认重载
  world.setSkyDarken(11);
  require(world.skyDarken == 11, "setSkyDarken stores the value");
  require(world.maxLocalRawBrightness(pos) == 4,
          "maxLocalRawBrightness(pos) uses skyDarken");
  world.advanceSkyDarken(-20);
  require(world.skyDarken == 0, "advanceSkyDarken clamps at 0");
  world.setSkyDarken(99);
  require(world.skyDarken == 15, "setSkyDarken clamps at 15");

  // difficulty 与 worldSpawn 前置状态
  require(world.difficulty == Difficulty::Normal,
          "default difficulty is normal");
  world.setDifficulty(Difficulty::Peaceful);
  require(world.difficulty == Difficulty::Peaceful, "setDifficulty stores");
  require(difficultyName(Difficulty::Hard) == "hard", "difficultyName");
  require(difficultyFromName("easy") == std::optional<Difficulty>{Difficulty::Easy},
          "difficultyFromName");
  require(difficultyFromId(3) == Difficulty::Hard, "difficultyFromId");
  require(difficultyFromId(7) == Difficulty::Hard,
          "difficultyFromId wraps like ByIdMap.WRAP");
  world.setWorldSpawn(Pos{12, 70, -5});
  require(world.worldSpawn == (Pos{12, 70, -5}), "setWorldSpawn stores the pos");
}

void testGetBiomeUsesBiomeManager() {
  World world(-64, 320);
  constexpr std::uint64_t kSeed = 0x5EED5EEDULL;
  world.setSeed(kSeed);
  auto biomes = std::make_shared<SectionBiomes>();
  biomes->palette = {"minecraft:desert", "minecraft:plains"};
  for (int qy = 0; qy < 4; ++qy)
    for (int qz = 0; qz < 4; ++qz)
      for (int qx = 0; qx < 4; ++qx)
        biomes->indices[static_cast<std::size_t>((qy * 4 + qz) * 4 + qx)] =
            static_cast<std::uint8_t>((qx + qz + qy) & 1);
  world.setSectionBiomes(0, 4, 0, std::move(biomes));

  const BiomeManager manager(BiomeManager::obfuscateSeed(
      static_cast<std::int64_t>(kSeed)));
  const BiomeManager::NoiseBiomeReader reader =
      [&world](int quartX, int quartY, int quartZ) {
        return world.getNoiseBiome(quartX, quartY, quartZ);
      };
  const std::array<Pos, 5> samples = {Pos{4, 68, 4}, Pos{11, 68, 11},
                                      Pos{6, 70, 9}, Pos{0, 64, 0},
                                      Pos{15, 79, 15}};
  for (const Pos pos : samples) {
    const std::string_view expected =
        manager.getBiome(pos.x, pos.y, pos.z, reader);
    const std::string_view actual = world.getBiome(pos);
    require(actual == expected,
            "World::getBiome must reproduce BiomeManager 3D scaling");
    require(actual == "minecraft:desert" || actual == "minecraft:plains",
            "World::getBiome must read from the section biome palette");
  }
  require(world.getBiome(Pos{500, 64, 500}) == "minecraft:plains",
          "unloaded chunks fall back to plains");
}

void testMobTypeSpecSingleSourceOfTruth() {
  // Lookup parity for canonical and short names.
  const MobTypeSpec *ghastSpec = findMobTypeSpec("minecraft:ghast");
  require(ghastSpec != nullptr && ghastSpec == findMobTypeSpec("ghast"),
          "findMobTypeSpec resolves canonical and short names identically");
  require(findMobTypeSpec("minecraft:not_a_mob") == nullptr,
          "unknown species returns nullptr");

  // Single-source-of-truth parity across EVERY supported mob:
  // Mob::getMaxSpawnClusterSize() == spawnClusterSize(mob->type()).
  for (std::string_view typeId : supportedMobTypeIds()) {
    auto mob = createMob(typeId);
    require(mob != nullptr, "supported mob must construct: " + std::string(typeId));
    require(mob->mobSpec() != nullptr && mob->mobSpec()->id == typeId,
            "Mob caches its MobTypeSpec pointer: " + std::string(typeId));
    require(mob->getMaxSpawnClusterSize() == spawnClusterSize(mob->type()),
            "Mob::getMaxSpawnClusterSize must match spawnClusterSize for " +
                std::string(typeId));
  }

  // Spot-check exact 26.1 maxSpawnClusterSize overrides.
  require(createMob("minecraft:ghast")->getMaxSpawnClusterSize() == 1 &&
              spawnClusterSize(requireEntityType("minecraft:ghast")) == 1,
          "ghast maxSpawnClusterSize == 1");
  require(createMob("minecraft:pillager")->getMaxSpawnClusterSize() == 1 &&
              spawnClusterSize(requireEntityType("minecraft:pillager")) == 1,
          "pillager maxSpawnClusterSize == 1");
  require(spawnClusterSize(requireEntityType("minecraft:happy_ghast")) == 1,
          "happy_ghast maxSpawnClusterSize == 1");
  require(createMob("minecraft:horse")->getMaxSpawnClusterSize() == 6 &&
              spawnClusterSize(requireEntityType("minecraft:horse")) == 6,
          "horse maxSpawnClusterSize == 6");
  require(createMob("minecraft:cod")->getMaxSpawnClusterSize() == 8 &&
              spawnClusterSize(requireEntityType("minecraft:cod")) == 8,
          "cod maxSpawnClusterSize == 8");
  require(createMob("minecraft:wolf")->getMaxSpawnClusterSize() == 8 &&
              spawnClusterSize(requireEntityType("minecraft:wolf")) == 8,
          "wolf maxSpawnClusterSize == 8");
  require(createMob("minecraft:zombie")->getMaxSpawnClusterSize() == 4 &&
              spawnClusterSize(requireEntityType("minecraft:zombie")) == 4,
          "zombie maxSpawnClusterSize == 4");

  // spawnDimensionsScale single-source-of-truth.
  require(std::fabs(spawnDimensionsScale(requireEntityType("minecraft:slime")) -
                    4.0f) < 1e-6f &&
              std::fabs(
                  spawnDimensionsScale(requireEntityType("minecraft:magma_cube")) -
                  4.0f) < 1e-6f &&
              std::fabs(spawnDimensionsScale(requireEntityType("minecraft:zombie")) -
                        1.0f) < 1e-6f,
          "spawnDimensionsScale matches MobTypeSpec");

  // canBreatheUnderwater via MobTypeSpec.
  require(createMob("minecraft:cod")->canBreatheUnderwater() &&
              createMob("minecraft:drowned")->canBreatheUnderwater() &&
              createMob("minecraft:turtle")->canBreatheUnderwater() &&
              createMob("minecraft:axolotl")->canBreatheUnderwater() &&
              !createMob("minecraft:zombie")->canBreatheUnderwater() &&
              !createMob("minecraft:cow")->canBreatheUnderwater(),
          "canBreatheUnderwater matches MobTypeSpec");

  // removeWhenFarAway via MobTypeSpec.
  require(!createMob("minecraft:cow")->removeWhenFarAway(100000.0),
          "passive creature cow does not despawn");
  require(!createMob("minecraft:wandering_trader")->removeWhenFarAway(100000.0),
          "wandering_trader never despawns by distance");
  require(createMob("minecraft:zombie")->removeWhenFarAway(100000.0),
          "monster zombie despawns when far away");
  auto cat = createMob("minecraft:cat");
  cat->tickCount = 100;
  require(!cat->removeWhenFarAway(100000.0),
          "cat does not despawn before tickCount 2400");
  cat->tickCount = 2401;
  require(cat->removeWhenFarAway(100000.0),
          "unpersisted cat despawns after tickCount 2400");

  // babyDimensions via MobTypeSpec.
  auto babyZombie = createMob("minecraft:zombie");
  babyZombie->setBaby(true);
  const EntityDimensions zDims = babyZombie->dimensions();
  require(std::fabs(zDims.width - 0.49f) < 1e-5f &&
              std::fabs(zDims.height - 0.99f) < 1e-5f &&
              std::fabs(zDims.eyeHeight - 0.775f) < 1e-5f,
          "baby zombie dimensions come from MobTypeSpec");

  auto babyCow = createMob("minecraft:cow");
  babyCow->setBaby(true);
  const EntityDimensions cDims = babyCow->dimensions();
  const EntityDimensions cBase = babyCow->type().dimensions();
  require(std::fabs(cDims.width - cBase.width * 0.5f) < 1e-5f &&
              std::fabs(cDims.eyeHeight - 0.665f) < 1e-5f,
          "baby cow dimensions & eyeHeight override come from MobTypeSpec");

  auto babyHorse = createMob("minecraft:horse");
  babyHorse->setBaby(true);
  const EntityDimensions hDims = babyHorse->dimensions();
  const EntityDimensions hBase = babyHorse->type().dimensions();
  require(std::fabs(hDims.width - hBase.width * 0.7f) < 1e-5f &&
              std::fabs(hDims.height - hBase.height * 0.7f) < 1e-5f,
          "baby horse 0.7x dimensions come from MobTypeSpec");

  auto babyChicken = createMob("minecraft:chicken");
  babyChicken->setBaby(true);
  const EntityDimensions chDims = babyChicken->dimensions();
  require(std::fabs(chDims.width - 0.3f) < 1e-5f &&
              std::fabs(chDims.height - 0.4f) < 1e-5f &&
              std::fabs(chDims.eyeHeight - 0.28f) < 1e-5f,
          "baby chicken fixed dimensions come from MobTypeSpec");

  auto babyPig = createMob("minecraft:pig");
  babyPig->setBaby(true);
  const EntityDimensions pDims = babyPig->dimensions();
  const EntityDimensions pBase = babyPig->type().dimensions();
  require(std::fabs(pDims.width - pBase.width * 0.5f) < 1e-5f &&
              std::fabs(pDims.height - pBase.height * 0.5f) < 1e-5f,
          "baby pig default 0.5x dimensions come from MobTypeSpec");
}

} // namespace

int main(int argc, char **argv) {
  try {
    const std::filesystem::path worldgenDir =
        argc > 1 ? std::filesystem::path(argv[1])
                 : std::filesystem::path("assets/worldgen26_1");
    testMobCategoryTable();
    testEntityTypeMetadata();
    testWorldgenSpawnTables(worldgenDir);
    testGameRulesPersistence();
    testLegacyGameRules();
    testDimensionMonsterSettings();
    testSpawnCandidateChunks();
    testLightLayerQueries();
    testGetBiomeUsesBiomeManager();
    testMobTypeSpecSingleSourceOfTruth();
    std::cout << "mob_spawning_metadata tests passed\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "mob_spawning_metadata test failed: " << ex.what() << "\n";
    return 1;
  }
}

