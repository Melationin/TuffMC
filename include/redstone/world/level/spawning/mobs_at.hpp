#pragma once
// 26.1 运行期刷怪表选择层（S-2）。逐条对照的 Java 源码：
//   * world/level/chunk/ChunkGenerator.java:441-467（getMobsAt：结构覆盖 -> 群系回退）
//   * world/level/NaturalSpawner.java:322-355（mobsAt / isInNetherFortressBounds）
//   * world/level/StructureManager.java（getStructureAt / getStructureWithPieceAt）
//   * world/level/levelgen/structure/structures/NetherFortressStructure.java:20-26
//   * util/random/WeightedList.java（总权重 0 == 空表的抽样语义）
//
// 结构查询真实读取已生成区块的 structureStarts / structureReferences
// （ChunkStructureData，Proto 与 World 共享同一份 opaque 缓存），没有「永远返回空」的桩。

#include "redstone/world/level/engine_types.hpp"
#include "redstone/world/entity/mob_category.hpp"
#include "redstone/world/levelgen/noise_router.hpp"
#include "redstone/world/levelgen/structure.hpp"

#include <optional>
#include <string_view>
#include <vector>

namespace redstone {

class Random;
class World;

template <int NX, int NY, int NZ> class LocalSectionCache;

namespace worldgen {
class RandomSource;
} // namespace worldgen

// 对应 26.1 WeightedList<MobSpawnSettings.SpawnerData>：
//   * totalWeight == 0 -> isEmpty()（getRandom 返回 nullopt，绝不除以 0）；
//   * getRandom(random) = random.nextInt(totalWeight)，再按条目权重累减定位。
// 之所以按值返回，是因为 mobsAt 的结果可能来自群系表、结构覆盖表或要塞硬编码表，
// 三者生命周期不同（S-4 只在当次抽样内使用）。
class WeightedSpawnList {
public:
  WeightedSpawnList() = default;
  explicit WeightedSpawnList(std::vector<worldgen::MobSpawnerData> entries);

  static const WeightedSpawnList &empty();

  const std::vector<worldgen::MobSpawnerData> &entries() const noexcept {
    return entries_;
  }
  int totalWeight() const noexcept { return totalWeight_; }
  // 对应 WeightedList.isEmpty()：只要总权重为 0 就是空表（即使 entries 非空）。
  bool isEmpty() const noexcept { return totalWeight_ == 0; }
  // 对应 WeightedList.contains(E)：按 26.1 SpawnerData record 的逐字段相等比较
  // （type / minCount / maxCount），用于 NaturalSpawner.canSpawnMobAt。
  bool contains(const worldgen::MobSpawnerData &entry) const;
  // 对应 WeightedList.getRandom(RandomSource)。
  std::optional<worldgen::MobSpawnerData> getRandom(Random &random) const;
  // 生成期（S-3）的同一抽样：世界生成使用 `worldgen::RandomSource`（`WorldgenRandom`），
  // 与运行期的 `redstone::Random` 是两套随机源，不能互相替代。
  std::optional<worldgen::MobSpawnerData>
  getRandom(worldgen::RandomSource &random) const;

private:
  std::vector<worldgen::MobSpawnerData> entries_;
  int totalWeight_ = 0;
};

// 对应 StructureManager.getStructureAt(BlockPos, Structure)：以 pos 所在区块的
// structureReferences 为入口，在被引用区块的 starts 里找包围盒（pieces 并集）包含 pos 的起点。
// 返回副本：区块可能在调用后卸载，指针不安全。
std::optional<worldgen::StructureStart>
structureAt(World &world, Pos pos, std::string_view structureId);

// 对应 StructureManager.getStructureWithPieceAt(BlockPos, Structure)：任一结构片段包围盒包含 pos。
std::optional<worldgen::StructureStart>
structureWithPieceAt(World &world, Pos pos, std::string_view structureId);

// 对应 ChunkGenerator.getMobsAt 的结构覆盖部分：命中返回覆盖表指针，否则 nullptr（= 回退群系）。
// 覆盖类型 piece 用结构片段包围盒，full 用整个结构包围盒。
const worldgen::StructureSpawnOverride *
structureSpawnOverrideAt(World &world,
                         const worldgen::WorldgenRegistries &registries,
                         MobCategory category, Pos pos);

// 对应 NaturalSpawner.isInNetherFortressBounds：MONSTER + 脚下方块为 nether_bricks +
// 位于 fortress 结构有效包围盒内。
bool isInNetherFortressBounds(World &world, Pos pos, MobCategory category);

// 对应 NetherFortressStructure.FORTRESS_ENEMIES 的硬编码权重表（要塞特判专用）。
const WeightedSpawnList &fortressEnemies();

// 对应 NaturalSpawner.mobsAt：要塞特判 -> 结构 spawn_overrides -> 群系 MobSpawnSettings。
// biome 为空时使用 World::getBiome(pos)（26.1 的 level.getBiome(pos)）。
// 返回空表表示该位置该类别禁刷（ancient_city / trial_chambers 的显式空覆盖），
// 绝不是「调用方应回退」：回退已经在函数内部完成。
WeightedSpawnList mobsAt(World &world,
                         const worldgen::WorldgenRegistries &registries,
                         MobCategory category, Pos pos, std::string_view biome);

// 零分配版本的 mobsAt / contains / getRandom：直接返回底层注册表或静态表的向量引用，
// 避免运行期刷怪热路径每次抽取/校验都拷贝整张 WeightedSpawnList。
const std::vector<worldgen::MobSpawnerData> &
mobsAtEntries(World &world, const worldgen::WorldgenRegistries &registries,
              MobCategory category, Pos pos, std::string_view biome,
              const LocalSectionCache<3, 2, 3> *cache = nullptr);
bool weightedSpawnListContains(
    const std::vector<worldgen::MobSpawnerData> &entries,
    const worldgen::MobSpawnerData &entry);
std::optional<worldgen::MobSpawnerData>
weightedSpawnListGetRandom(const std::vector<worldgen::MobSpawnerData> &entries,
                           Random &random);

} // namespace redstone
