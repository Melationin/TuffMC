#include "tuff/world/level/spawning/mobs_at.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/extra_rules.hpp"
#endif

#include "tuff/world/chunk/local_section_cache.hpp"
#include "tuff/world/levelgen/random_source.hpp"

#include "tuff/world/level/chunk_map.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>

namespace tuff {
namespace {

// 从区块坐标读取结构缓存；区块未加载或没有结构数据时返回 nullptr。
const worldgen::ChunkStructureData *chunkStructureDataAt(World &world, int chunkX,
                                                        int chunkZ) {
  const WorldChunk *chunk = world.chunkMap().findWorldChunk(chunkX, chunkZ);
  return chunk ? worldgen::findChunkStructureData(*chunk) : nullptr;
}

bool startContainsPos(const worldgen::StructureStart &start, Pos pos,
                      worldgen::StructureSpawnBoundingBox boxType) {
  if (boxType == worldgen::StructureSpawnBoundingBox::Piece) {
    for (const worldgen::StructurePiece &piece : start.pieces) {
      if (piece.boundingBox.isInside(pos.x, pos.y, pos.z))
        return true;
    }
    return false;
  }
  return start.calculateBoundingBox().isInside(pos.x, pos.y, pos.z);
}

std::optional<int>
validatedTotalWeight(const std::vector<worldgen::MobSpawnerData> &entries) {
  std::int64_t total = 0;
  for (const worldgen::MobSpawnerData &entry : entries) {
    if (entry.weight < 0)
      return std::nullopt;
    total += entry.weight;
    if (total > std::numeric_limits<std::int32_t>::max())
      return std::nullopt;
  }
  return static_cast<int>(total);
}

} // namespace

namespace spawning_detail {

int nextIntForSpawn(Random &random, int bound) {
  if ((bound & (bound - 1)) == 0)
    return random.nextInt(bound);

  // A full-width draw advances the same LCG step as Java's next(31).
  int bits;
  int value;
  do {
    bits = static_cast<int>(static_cast<std::uint32_t>(random.nextInt()) >> 1);
    value = bits % bound;
  } while (static_cast<std::int64_t>(bits) - value + (bound - 1) >
           std::numeric_limits<std::int32_t>::max());
  return value;
}

} // namespace spawning_detail

WeightedSpawnList::WeightedSpawnList(std::vector<worldgen::MobSpawnerData> entries)
    : entries_(std::move(entries)) {
  if (const auto total = validatedTotalWeight(entries_))
    totalWeight_ = *total;
  else
    entries_.clear();
}

const WeightedSpawnList &WeightedSpawnList::empty() {
  static const WeightedSpawnList kEmpty;
  return kEmpty;
}

bool WeightedSpawnList::contains(const worldgen::MobSpawnerData &entry) const {
  return weightedSpawnListContains(entries_, entry);
}

bool weightedSpawnListContains(
    const std::vector<worldgen::MobSpawnerData> &entries,
    const worldgen::MobSpawnerData &entry) {
  return std::find_if(entries.begin(), entries.end(),
                      [&entry](const worldgen::MobSpawnerData &candidate) {
                        return candidate.entityType == entry.entityType &&
                               candidate.minCount == entry.minCount &&
                               candidate.maxCount == entry.maxCount;
                      }) != entries.end();
}

namespace {
// 两种随机源（运行期 `tuff::Random` 与生成期 `worldgen::RandomSource`）共用
// 同一个「权重累减」抽样算法，避免两份实现漂移。
template <typename NextInt>
std::optional<worldgen::MobSpawnerData>
sampleWeighted(const std::vector<worldgen::MobSpawnerData> &entries,
               int totalWeight, NextInt &&nextInt) {
  if (totalWeight == 0)
    return std::nullopt;
  int selection = nextInt(totalWeight);
  for (const worldgen::MobSpawnerData &entry : entries) {
    selection -= entry.weight;
    if (selection < 0)
      return entry;
  }
  // 只有权重全为 0 时会走到这里，而那种情况 totalWeight == 0 已在上面返回。
  return std::nullopt;
}

bool isInNetherFortressBoundsCached(World &world, Pos pos, MobCategory category,
                                    const LocalSectionCache<3, 2, 3> *cache) {
  if (category != MobCategory::Monster)
    return false;
  const Pos below{pos.x, pos.y - 1, pos.z};
  const BlockState state =
      cache ? cache->getBlock(below.x, below.y, below.z)
            : world.getBlock(below);
  if (!state.is(Blocks::NETHER_BRICKS))
    return false;
  return structureAt(world, pos, "minecraft:fortress").has_value();
}
} // namespace

std::optional<worldgen::MobSpawnerData>
weightedSpawnListGetRandom(const std::vector<worldgen::MobSpawnerData> &entries,
                           Random &random) {
  const int totalWeight = validatedTotalWeight(entries).value_or(0);
  return sampleWeighted(entries, totalWeight, [&random](int bound) {
    return spawning_detail::nextIntForSpawn(random, bound);
  });
}

std::optional<worldgen::MobSpawnerData>
WeightedSpawnList::getRandom(Random &random) const {
  return sampleWeighted(entries_, totalWeight_, [&random](int bound) {
    return spawning_detail::nextIntForSpawn(random, bound);
  });
}

std::optional<worldgen::MobSpawnerData>
WeightedSpawnList::getRandom(worldgen::RandomSource &random) const {
  return sampleWeighted(entries_, totalWeight_,
                        [&random](int bound) { return random.nextInt(bound); });
}

std::optional<worldgen::StructureStart>
structureAt(World &world, Pos pos, std::string_view structureId) {
  const int chunkX = pos.x >> 4;
  const int chunkZ = pos.z >> 4;
  const worldgen::ChunkStructureData *data =
      chunkStructureDataAt(world, chunkX, chunkZ);
  if (data == nullptr)
    return std::nullopt;
  const auto refIt = data->references.find(structureId);
  if (refIt == data->references.end())
    return std::nullopt;
  for (const ChunkTicketPos &reference : refIt->second) {
    const worldgen::ChunkStructureData *source =
        chunkStructureDataAt(world, reference.x, reference.z);
    if (source == nullptr)
      continue;
    const auto startIt = source->starts.find(structureId);
    if (startIt == source->starts.end() || !startIt->second.isValid())
      continue;
    if (startIt->second.calculateBoundingBox().isInside(pos.x, pos.y, pos.z))
      return startIt->second;
  }
  return std::nullopt;
}

std::optional<worldgen::StructureStart>
structureWithPieceAt(World &world, Pos pos, std::string_view structureId) {
  const worldgen::ChunkStructureData *data =
      chunkStructureDataAt(world, pos.x >> 4, pos.z >> 4);
  if (data == nullptr)
    return std::nullopt;
  const auto refIt = data->references.find(structureId);
  if (refIt == data->references.end())
    return std::nullopt;
  for (const ChunkTicketPos &reference : refIt->second) {
    const worldgen::ChunkStructureData *source =
        chunkStructureDataAt(world, reference.x, reference.z);
    if (source == nullptr)
      continue;
    const auto startIt = source->starts.find(structureId);
    if (startIt == source->starts.end() || !startIt->second.isValid())
      continue;
    for (const worldgen::StructurePiece &piece : startIt->second.pieces) {
      if (piece.boundingBox.isInside(pos.x, pos.y, pos.z))
        return startIt->second;
    }
  }
  return std::nullopt;
}

const worldgen::StructureSpawnOverride *
structureSpawnOverrideAt(World &world,
                         const worldgen::WorldgenRegistries &registries,
                         MobCategory category, Pos pos) {
  const worldgen::ChunkStructureData *data =
      chunkStructureDataAt(world, pos.x >> 4, pos.z >> 4);
  if (data == nullptr)
    return nullptr;
  // Java 遍历的是 HashMap<Structure, LongSet>，顺序未定义；本实现按结构资源 ID 排序，
  // 保证确定性（同一坐标的覆盖选择可复现），这与原版「任一命中即返回」的语义等价。
  for (const auto &[structureId, references] : data->references) {
    const worldgen::StructureSpawnSettings *settings =
        registries.findStructureSpawnSettings(structureId);
    const worldgen::StructureSpawnOverride *override =
        settings ? settings->overrideFor(category) : nullptr;
#ifdef TUFF_CARPET
    if (category == MobCategory::Monster) {
      using Box = worldgen::StructureSpawnBoundingBox;
      using Override = worldgen::StructureSpawnOverride;
      static const Override pyramid{Box::Structure, {{"minecraft:husk", 1, 1, 1}}};
      static const Override city{Box::Piece, {{"minecraft:shulker", 4, 4, 1}}};
      static const Override bastion{Box::Piece, {{"minecraft:piglin_brute", 1, 2, 5},
                                                {"minecraft:piglin", 2, 4, 10},
                                                {"minecraft:hoglin", 1, 2, 2}}};
      if (carpet::huskSpawningInTemples && structureId == "minecraft:desert_pyramid")
        override = &pyramid;
      if (carpet::shulkerSpawningInEndCities && structureId == "minecraft:end_city")
        override = &city;
      if (carpet::piglinsSpawningInBastions && structureId == "minecraft:bastion_remnant")
        override = &bastion;
    }
#endif
    if (override == nullptr)
      continue;
    for (const ChunkTicketPos &reference : references) {
      const worldgen::ChunkStructureData *source =
          chunkStructureDataAt(world, reference.x, reference.z);
      if (source == nullptr)
        continue;
      const auto startIt = source->starts.find(structureId);
      if (startIt == source->starts.end() || !startIt->second.isValid())
        continue;
      if (startContainsPos(startIt->second, pos, override->boundingBox))
        return override;
    }
  }
  return nullptr;
}

bool isInNetherFortressBounds(World &world, Pos pos, MobCategory category) {
  return isInNetherFortressBoundsCached(world, pos, category, nullptr);
}

const WeightedSpawnList &fortressEnemies() {
  // NetherFortressStructure.FORTRESS_ENEMIES（26.1 硬编码表）。数据包里的 fortress
  // spawn_overrides 当前与它数值相同，但两者是不同路径：要塞特判用整结构包围盒，
  // 通用结构覆盖用 piece 包围盒，测试用两段 piece 的并集区分。
  //   blaze(2,3) w10 / zombified_piglin(4,4) w5 / wither_skeleton(5,5) w8 /
  //   skeleton(5,5) w2 / magma_cube(4,4) w3
  static const WeightedSpawnList kFortressEnemies(
      std::vector<worldgen::MobSpawnerData>{
          {"minecraft:blaze", 2, 3, 10},
          {"minecraft:zombified_piglin", 4, 4, 5},
          {"minecraft:wither_skeleton", 5, 5, 8},
          {"minecraft:skeleton", 5, 5, 2},
          {"minecraft:magma_cube", 4, 4, 3},
      });
  return kFortressEnemies;
}

const std::vector<worldgen::MobSpawnerData> &
mobsAtEntries(World &world, const worldgen::WorldgenRegistries &registries,
              MobCategory category, Pos pos, std::string_view biome,
              const LocalSectionCache<3, 2, 3> *cache) {
  static const std::vector<worldgen::MobSpawnerData> kEmpty;
  // 1) 下界要塞特判（NaturalSpawner.mobsAt 的三元表达式）。
  if (isInNetherFortressBoundsCached(world, pos, category, cache))
    return fortressEnemies().entries();

  // 2) 通用 StructureSpawnOverride（piece / full 包围盒）。
  if (const worldgen::StructureSpawnOverride *override =
          structureSpawnOverrideAt(world, registries, category, pos))
    return override->spawns;

  // 3) 回退到目标坐标的生物群系 MobSpawnSettings。
  const worldgen::BiomeSpawnSettings *settings =
      biome.empty() ? nullptr : registries.findBiomeSpawnSettings(biome);
  if (settings == nullptr)
    settings = registries.findBiomeSpawnSettings(world.getBiome(pos));
  if (settings == nullptr) {
    // 群系不在注册表中（自定义/未知数据包群系）：原版会 fail-fast 崩溃，
    // 这里选择「该类别禁刷」这一保守结果，绝不伪造一份群系表。
    return kEmpty;
  }
  return settings->spawns(category);
}

WeightedSpawnList mobsAt(World &world,
                         const worldgen::WorldgenRegistries &registries,
                         MobCategory category, Pos pos, std::string_view biome) {
  return WeightedSpawnList(
      mobsAtEntries(world, registries, category, pos, biome, nullptr));
}

} // namespace tuff
