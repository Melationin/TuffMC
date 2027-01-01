#include "tuff/world/level/spawning/spawn_placement.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/extra_rules.hpp"
#include "tuff/world/level/spawning/mobs_at.hpp"
#endif

#include "tuff/core/tag_registry.hpp"
#include "tuff/world/chunk/local_section_cache.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/levelgen/world_gen_region.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/random_source.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

namespace tuff {
// S-3 的生成期判定统一使用 worldgen 的区域视图；不写全局 `using namespace`，
// 只引入这一个类型名，避免判定代码里反复出现限定名。
using worldgen::WorldGenRegion;

namespace {

// 26.1 的方块标签查询：通过世界级（数据包可重载）标签快照查询。
bool blockTagged(World &world, const BlockState &state, std::string_view tag) {
  return world.hasBlockTag(state, tag).value_or(false);
}

BlockState readBlockCached(World &world,
                           const LocalSectionCache<3, 2, 3> *cache, Pos pos) {
  return cache ? cache->getBlock(pos.x, pos.y, pos.z) : world.getBlock(pos);
}

FluidState fluidStateFromBlock(const BlockState &state) {
  if (state.isAir())
    return FluidState{};
  // SimpleWaterloggedBlock.getFluidState：waterlogged=true 时返回水源流体。
  if (waterloggedOf(state))
    return FluidState(Fluids::water(), 8, false);
  return fluidStateOf(state);
}

FluidState spawnFluidStateAtCached(World &world,
                                   const LocalSectionCache<3, 2, 3> *cache,
                                   Pos pos) {
  return fluidStateFromBlock(readBlockCached(world, cache, pos));
}

bool belowHasTagCached(World &world, const LocalSectionCache<3, 2, 3> *cache,
                       Pos pos, std::string_view tag) {
  return blockTagged(
      world, readBlockCached(world, cache, Pos{pos.x, pos.y - 1, pos.z}), tag);
}

bool belowHasTag(World &world, Pos pos, std::string_view tag) {
  return belowHasTagCached(world, nullptr, pos, tag);
}

bool brightEnoughToSpawn(World &world, EntitySpawnReason reason, Pos pos) {
  // Animal.isBrightEnoughToSpawn = getRawBrightness(pos, 0) > 8。
  return entitySpawnReasonIgnoresLightRequirements(reason) ||
         world.maxLocalRawBrightness(pos, 0) > 8;
}

bool isSpawnerReason(EntitySpawnReason reason) {
  return entitySpawnReasonIsSpawner(reason);
}

// 26.1 BlockBehaviour.isSignalSource 的全部覆写方（grep 'boolean isSignalSource'）：
// 压力板 / 按钮 / 阳光探测器 / 探测铁轨 / 二极管（中继器+比较器）/ 唱片机 / 讲台 / 拉杆 /
// 避雷针 / 观察者 / PoweredBlock（红石块）/ 红石火把 / 红石线 / 幽匿感测体 / 标靶 /
// 陷阱箱 / 绊线钩。既有 isRedstoneSignalSource 覆盖了其中 14 种，
// 未收录 JUKEBOX / LIGHTNING_ROD / SCULK_SENSOR 三种；红石线在该函数里还受
// wireShouldSignal 调试开关影响，而 26.1 的 RedStoneWireBlock.isSignalSource 恒为 true。
// 刷怪判定必须与 Java 完全一致，因此这里补齐这三项与红石线的无条件分支。
bool isSignalSourceForSpawning(const World &world, const BlockState &state) {
  const Block &block = state.block();
  if (block.is(Blocks::JUKEBOX) || block.is(Blocks::LIGHTNING_ROD) ||
      block.is(Blocks::SCULK_SENSOR))
    return true;
  if (block.is(Blocks::REDSTONE_WIRE))
    return true;
  return isRedstoneSignalSource(world, state);
}

bool checkMobSpawnRulesImpl(const EntityType &type, World &world,
                            EntitySpawnReason reason, Pos pos,
                            const LocalSectionCache<3, 2, 3> *cache) {
  const Pos below{pos.x, pos.y - 1, pos.z};
  return isSpawnerReason(reason) ||
         stateIsValidSpawn(readBlockCached(world, cache, below), world, below,
                           type);
}

bool checkMonsterSpawnRulesImpl(const EntityType &type, World &world,
                                const worldgen::WorldgenRegistries *,
                                EntitySpawnReason reason, Pos pos,
                                Random &random,
                                const LocalSectionCache<3, 2, 3> *cache) {
  return world.difficulty != Difficulty::Peaceful &&
         (entitySpawnReasonIgnoresLightRequirements(reason) ||
          isDarkEnoughToSpawn(world, pos, random)) &&
         checkMobSpawnRulesImpl(type, world, reason, pos, cache);
}

bool checkAnyLightMonsterSpawnRulesImpl(
    const EntityType &type, World &world, const worldgen::WorldgenRegistries *,
    EntitySpawnReason reason, Pos pos, Random &,
    const LocalSectionCache<3, 2, 3> *cache) {
  return world.difficulty != Difficulty::Peaceful &&
         checkMobSpawnRulesImpl(type, world, reason, pos, cache);
}

bool checkSurfaceMonstersSpawnRulesImpl(
    const EntityType &type, World &world,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, Random &random, const LocalSectionCache<3, 2, 3> *cache) {
  return checkMonsterSpawnRulesImpl(type, world, registries, reason, pos,
                                    random, cache) &&
         (isSpawnerReason(reason) || canSeeSky(world, pos)
#ifdef TUFF_CARPET
          || (carpet::huskSpawningInTemples && type.name == "minecraft:husk" &&
              structureAt(world, pos, "minecraft:desert_pyramid").has_value())
#endif
          );
}

template <auto CachedFn>
bool uncachedRuleThunk(const EntityType &type, World &world,
                       const worldgen::WorldgenRegistries *registries,
                       EntitySpawnReason reason, Pos pos, Random &random) {
  return CachedFn(type, world, registries, reason, pos, random, nullptr);
}

// ---- 26.1 逐品种谓词（SpawnPlacements.java 静态块的逐条移植）----

bool ruleAnimal(const EntityType &, World &world,
                const worldgen::WorldgenRegistries *, EntitySpawnReason reason,
                Pos pos, Random &, const LocalSectionCache<3, 2, 3> *cache) {
  return belowHasTagCached(world, cache, pos, "minecraft:animals_spawnable_on") &&
         brightEnoughToSpawn(world, reason, pos);
}

bool ruleMushroomCow(const EntityType &, World &world,
                     const worldgen::WorldgenRegistries *,
                     EntitySpawnReason reason, Pos pos, Random &,
                     const LocalSectionCache<3, 2, 3> *cache) {
  return belowHasTagCached(world, cache, pos,
                           "minecraft:mooshrooms_spawnable_on") &&
         brightEnoughToSpawn(world, reason, pos);
}

// WaterAnimal.checkSurfaceWaterAnimalSpawnRules 与
// AgeableWaterCreature.checkSurfaceAgeableWaterCreatureSpawnRules 在 26.1 完全一致。
bool ruleSurfaceWaterAnimal(const EntityType &, World &world,
                            const worldgen::WorldgenRegistries *,
                            EntitySpawnReason, Pos pos, Random &,
                            const LocalSectionCache<3, 2, 3> *cache) {
  const int minSpawnLevel = world.seaLevel - 13;
  const Pos above{pos.x, pos.y + 1, pos.z};
  return pos.y >= minSpawnLevel && pos.y <= world.seaLevel &&
         fluidHasTag(spawnFluidStateAtCached(world, cache,
                                             Pos{pos.x, pos.y - 1, pos.z})
                         .getType(),
                     FluidTag::Water) &&
         readBlockCached(world, cache, above).is(Blocks::WATER);
}

bool ruleNautilus(const EntityType &, World &world,
                  const worldgen::WorldgenRegistries *, EntitySpawnReason,
                  Pos pos, Random &, const LocalSectionCache<3, 2, 3> *cache) {
  const int minSpawnLevel = world.seaLevel - 25;
  const Pos above{pos.x, pos.y + 1, pos.z};
  return pos.y >= minSpawnLevel && pos.y <= world.seaLevel - 5 &&
         fluidHasTag(spawnFluidStateAtCached(world, cache,
                                             Pos{pos.x, pos.y - 1, pos.z})
                         .getType(),
                     FluidTag::Water) &&
         readBlockCached(world, cache, above).is(Blocks::WATER);
}

bool ruleAxolotl(const EntityType &, World &world,
                 const worldgen::WorldgenRegistries *, EntitySpawnReason,
                 Pos pos, Random &, const LocalSectionCache<3, 2, 3> *cache) {
  return belowHasTagCached(world, cache, pos, "minecraft:axolotls_spawnable_on");
}

bool ruleGlowSquid(const EntityType &, World &world,
                   const worldgen::WorldgenRegistries *, EntitySpawnReason,
                   Pos pos, Random &,
                   const LocalSectionCache<3, 2, 3> *cache) {
  return pos.y <= world.seaLevel - 33 &&
         world.maxLocalRawBrightness(pos, 0) == 0 &&
         readBlockCached(world, cache, pos).is(Blocks::WATER);
}

bool ruleGuardian(const EntityType &, World &world,
                  const worldgen::WorldgenRegistries *, EntitySpawnReason reason,
                  Pos pos, Random &random,
                  const LocalSectionCache<3, 2, 3> *cache) {
  return (random.nextInt(20) == 0 || !canSeeSkyFromBelowWater(world, pos)) &&
         world.difficulty != Difficulty::Peaceful &&
         (isSpawnerReason(reason) ||
          fluidHasTag(spawnFluidStateAtCached(world, cache, pos).getType(),
                      FluidTag::Water)) &&
         fluidHasTag(spawnFluidStateAtCached(world, cache,
                                             Pos{pos.x, pos.y - 1, pos.z})
                         .getType(),
                     FluidTag::Water);
}

bool ruleDrowned(const EntityType &, World &world,
                 const worldgen::WorldgenRegistries *registries,
                 EntitySpawnReason reason, Pos pos, Random &random,
                 const LocalSectionCache<3, 2, 3> *cache) {
  (void)registries;
  const bool waterBelow = fluidHasTag(
      spawnFluidStateAtCached(world, cache, Pos{pos.x, pos.y - 1, pos.z})
          .getType(),
      FluidTag::Water);
  if (!waterBelow && !isSpawnerReason(reason))
    return false;
  const bool canMonsterSpawn =
      world.difficulty != Difficulty::Peaceful &&
      (entitySpawnReasonIgnoresLightRequirements(reason) ||
       isDarkEnoughToSpawn(world, pos, random)) &&
      (isSpawnerReason(reason) ||
       fluidHasTag(spawnFluidStateAtCached(world, cache, pos).getType(),
                   FluidTag::Water));
  if (!canMonsterSpawn ||
      (!isSpawnerReason(reason) && reason != EntitySpawnReason::Reinforcement)) {
    if (world.hasTag(world.getBiome(pos),
                     BiomeTag::MoreFrequentDrownedSpawns))
      return random.nextInt(15) == 0 && canMonsterSpawn;
    return random.nextInt(40) == 0 && pos.y < world.seaLevel - 5 &&
           canMonsterSpawn;
  }
  return true;
}

bool ruleBat(const EntityType &type, World &world,
             const worldgen::WorldgenRegistries *, EntitySpawnReason reason,
             Pos pos, Random &random,
             const LocalSectionCache<3, 2, 3> *cache) {
  // 26.1 Bat.checkBatSpawnRules checks pos.getY() >= level.getHeightmapPos(WORLD_SURFACE, pos).getY()
  // where getHeightmapPos returns firstAvailable = world.height(WorldSurface) + 1.
  if (pos.y >= world.height(HeightmapType::WorldSurface, pos.x, pos.z) + 1)
    return false;
  // 26.1 是 random.nextBoolean()；本仓库的 Random 没有独立 nextBoolean，
  // 这里用等价的均匀 1 位抽样（不锁定随机序列，见 docs/entities.md）。
  if (random.nextInt(2) != 0)
    return false;
  if (world.maxLocalRawBrightness(pos) > random.nextInt(4))
    return false;
  if (!belowHasTagCached(world, cache, pos, "minecraft:bats_spawnable_on"))
    return false;
  return checkMobSpawnRulesImpl(type, world, reason, pos, cache);
}

bool ruleSlime(const EntityType &type, World &world,
               const worldgen::WorldgenRegistries *registries,
               EntitySpawnReason reason, Pos pos, Random &random,
               const LocalSectionCache<3, 2, 3> *cache) {
  (void)registries;
  if (world.difficulty == Difficulty::Peaceful)
    return false;
  if (isSpawnerReason(reason))
    return checkMobSpawnRulesImpl(type, world, reason, pos, cache);
  // Slime.checkSlimeSpawnRules：沼泽/红树林沼泽 50 < y < 70 的月相概率分支。
  // surfaceSlimeSpawnChance 对应 EnvironmentAttributes.SURFACE_SLIME_SPAWN_CHANCE
  // （26.1 由月相时间线调制为 0.0..0.5，TODO(S-5) 见 engine.hpp）。
  if (world.hasTag(world.getBiome(pos), BiomeTag::AllowsSurfaceSlimeSpawns) &&
      pos.y > 50 && pos.y < 70) {
    if (random.nextFloat() < world.surfaceSlimeSpawnChance &&
        world.maxLocalRawBrightness(pos) <= random.nextInt(8))
      return checkMobSpawnRulesImpl(type, world, reason, pos, cache);
  }
  // 26.1 的 WorldGenLevel 分支：ServerLevel 实现 WorldGenLevel，运行期同样生效。
  const bool slimeChunk = isSlimeChunk(static_cast<std::int64_t>(world.seed),
                                       pos.x >> 4, pos.z >> 4);
  if (random.nextInt(10) == 0 && slimeChunk && pos.y < 40)
    return checkMobSpawnRulesImpl(type, world, reason, pos, cache);
  return false;
}

bool ruleGhast(const EntityType &type, World &world,
               const worldgen::WorldgenRegistries *, EntitySpawnReason reason,
               Pos pos, Random &random,
               const LocalSectionCache<3, 2, 3> *cache) {
  return world.difficulty != Difficulty::Peaceful &&
         random.nextInt(20) == 0 &&
         checkMobSpawnRulesImpl(type, world, reason, pos, cache);
}

bool ruleMagmaCube(const EntityType &, World &world,
                   const worldgen::WorldgenRegistries *, EntitySpawnReason,
                   Pos, Random &, const LocalSectionCache<3, 2, 3> *) {
  return world.difficulty != Difficulty::Peaceful;
}

bool ruleStrider(const EntityType &, World &world,
                 const worldgen::WorldgenRegistries *, EntitySpawnReason, Pos pos,
                 Random &, const LocalSectionCache<3, 2, 3> *cache) {
  Pos checkPos = pos;
  do {
    checkPos.y += 1;
  } while (fluidHasTag(spawnFluidStateAtCached(world, cache, checkPos).getType(),
                       FluidTag::Lava));
  return readBlockCached(world, cache, checkPos).isAir();
}

bool ruleZombifiedPiglin(const EntityType &, World &world,
                         const worldgen::WorldgenRegistries *,
                         EntitySpawnReason, Pos pos, Random &,
                         const LocalSectionCache<3, 2, 3> *cache) {
  return world.difficulty != Difficulty::Peaceful &&
         !readBlockCached(world, cache, Pos{pos.x, pos.y - 1, pos.z})
              .is(Blocks::NETHER_WART_BLOCK);
}

bool rulePiglin(const EntityType &, World &world,
                const worldgen::WorldgenRegistries *, EntitySpawnReason, Pos pos,
                Random &, const LocalSectionCache<3, 2, 3> *cache) {
  return !readBlockCached(world, cache, Pos{pos.x, pos.y - 1, pos.z})
              .is(Blocks::NETHER_WART_BLOCK);
}

bool ruleOcelot(const EntityType &, World &, const worldgen::WorldgenRegistries *,
                EntitySpawnReason, Pos, Random &random,
                const LocalSectionCache<3, 2, 3> *) {
  return random.nextInt(3) != 0;
}

bool rulePolarBear(const EntityType &type, World &world,
                   const worldgen::WorldgenRegistries *registries,
                   EntitySpawnReason reason, Pos pos, Random &random,
                   const LocalSectionCache<3, 2, 3> *cache) {
  if (world.hasTag(world.getBiome(pos),
                   BiomeTag::PolarBearsSpawnOnAlternateBlocks))
    return brightEnoughToSpawn(world, reason, pos) &&
           belowHasTagCached(world, cache, pos,
                             "minecraft:polar_bears_spawnable_on_alternate");
  return ruleAnimal(type, world, registries, reason, pos, random, cache);
}

bool ruleTurtle(const EntityType &, World &world,
                const worldgen::WorldgenRegistries *, EntitySpawnReason reason,
                Pos pos, Random &, const LocalSectionCache<3, 2, 3> *cache) {
  return pos.y < world.seaLevel + 4 &&
         belowHasTagCached(world, cache, pos, "minecraft:sand") &&
         brightEnoughToSpawn(world, reason, pos);
}

bool ruleTropicalFish(const EntityType &type, World &world,
                      const worldgen::WorldgenRegistries *registries,
                      EntitySpawnReason reason, Pos pos, Random &random,
                      const LocalSectionCache<3, 2, 3> *cache) {
  if (!fluidHasTag(spawnFluidStateAtCached(world, cache,
                                           Pos{pos.x, pos.y - 1, pos.z})
                       .getType(),
                   FluidTag::Water) ||
      !readBlockCached(world, cache, Pos{pos.x, pos.y + 1, pos.z})
           .is(Blocks::WATER))
    return false;
  return world.hasTag(world.getBiome(pos),
                      BiomeTag::AllowsTropicalFishSpawnsAtAnyHeight) ||
         ruleSurfaceWaterAnimal(type, world, registries, reason, pos, random,
                                cache);
}

// 注：SKELETON_HORSE 不在 S-1 的 55 种白名单内，故不登记（谓词表与白名单严格一致）。

bool ruleStray(const EntityType &type, World &world,
               const worldgen::WorldgenRegistries *registries,
               EntitySpawnReason reason, Pos pos, Random &random,
               const LocalSectionCache<3, 2, 3> *cache) {
  Pos checkSkyPos = pos;
  do {
    checkSkyPos.y += 1;
  } while (readBlockCached(world, cache, checkSkyPos).is(Blocks::POWDER_SNOW));
  return checkMonsterSpawnRulesImpl(type, world, registries, reason, pos,
                                    random, cache) &&
         (isSpawnerReason(reason) ||
          canSeeSky(world, Pos{checkSkyPos.x, checkSkyPos.y - 1, checkSkyPos.z}));
}

bool rulePatrollingMonster(const EntityType &type, World &world,
                           const worldgen::WorldgenRegistries *registries,
                           EntitySpawnReason reason, Pos pos, Random &random,
                           const LocalSectionCache<3, 2, 3> *cache) {
  return blockLightAt(world, pos) > 8
             ? false
             : checkAnyLightMonsterSpawnRulesImpl(type, world, registries,
                                                  reason, pos, random, cache);
}

bool ruleMobFallback(const EntityType &type, World &world,
                     const worldgen::WorldgenRegistries *,
                     EntitySpawnReason reason, Pos pos, Random &,
                     const LocalSectionCache<3, 2, 3> *cache) {
  return checkMobSpawnRulesImpl(type, world, reason, pos, cache);
}

bool ruleEndermite(const EntityType &type, World &world,
                   const worldgen::WorldgenRegistries *registries,
                   EntitySpawnReason reason, Pos pos, Random &random,
                   const LocalSectionCache<3, 2, 3> *cache) {
  if (!checkAnyLightMonsterSpawnRulesImpl(type, world, registries, reason, pos,
                                          random, cache)) {
    return false;
  }
  if (isSpawnerReason(reason)) {
    return true;
  }
  const Vec3 center{static_cast<double>(pos.x) + 0.5,
                    static_cast<double>(pos.y) + 0.5,
                    static_cast<double>(pos.z) + 0.5};
  bool hasNearbyPlayer = false;
  world.playerGrid().forEachNonSpectatorPlayerInRadius(
      center, 5.0, [&](Entity &e) {
        const auto *sp = dynamic_cast<const ServerPlayer *>(&e);
        if (sp && sp->creative)
          return true;
        const Vec3 d = e.position - center;
        if (d.lengthSqr() < 25.0) {
          hasNearbyPlayer = true;
          return false;
        }
        return true;
      });
  return !hasNearbyPlayer;
}

} // namespace

std::string_view spawnPlacementTypeName(SpawnPlacementType type) noexcept {
  switch (type) {
  case SpawnPlacementType::NoRestrictions:
    return "no_restrictions";
  case SpawnPlacementType::InWater:
    return "in_water";
  case SpawnPlacementType::InLava:
    return "in_lava";
  case SpawnPlacementType::OnGround:
    return "on_ground";
  }
  return "on_ground";
}

std::optional<SpawnPlacementType>
spawnPlacementTypeFromName(std::string_view name) noexcept {
  if (name == "no_restrictions")
    return SpawnPlacementType::NoRestrictions;
  if (name == "in_water")
    return SpawnPlacementType::InWater;
  if (name == "in_lava")
    return SpawnPlacementType::InLava;
  if (name == "on_ground")
    return SpawnPlacementType::OnGround;
  return std::nullopt;
}

bool isWithinWorldBorder(Pos pos) noexcept {
  return worldgen::WorldGenRegionBorder{}.isWithinBounds(pos);
}

FluidState spawnFluidStateAt(World &world, Pos pos) {
  return fluidStateFromBlock(world.getBlock(pos));
}

bool canSeeSky(World &world, Pos pos) {
  // BlockAndLightGetter.canSeeSky = getBrightness(LightLayer.SKY, pos) >= 15。
  return skyLightAt(world, pos) >= 15;
}

bool canSeeSkyFromBelowWater(World &world, Pos pos) {
  if (pos.y >= world.seaLevel)
    return canSeeSky(world, pos);
  const Pos scanPoint{pos.x, world.seaLevel, pos.z};
  if (!canSeeSky(world, scanPoint))
    return false;
  for (Pos p{scanPoint.x, scanPoint.y - 1, scanPoint.z}; p.y > pos.y; p.y -= 1) {
    const BlockState state = world.getBlock(p);
    if (lightPropertiesOf(state).dampening > 0 && !state.block().isLiquid())
      return false;
  }
  return true;
}

int skyLightAt(World &world, Pos pos) {
  return world.skyBrightness(pos).value_or(0);
}

int blockLightAt(World &world, Pos pos) {
  return world.blockBrightness(pos).value_or(0);
}

bool isCollisionShapeFullBlock(World &world, Pos pos, const BlockState &state) {
  if (state.is(Blocks::MOVING_PISTON)) {
    // 移动活塞的碰撞形状是位置敏感的（读取 PistonMovingBlockEntity 的推进进度）。
    const VoxelShape shape = collisionShape(world, pos, state);
    return shape.size() == 1 && shape.front().x0 <= 0.0 &&
           shape.front().y0 <= 0.0 && shape.front().z0 <= 0.0 &&
           shape.front().x1 >= 16.0 && shape.front().y1 >= 16.0 &&
           shape.front().z1 >= 16.0;
  }
  return stateCollisionKindId(state.id()) == BlockCollisionKind::FullCube;
}

namespace {
// BlockStateBase.isValidSpawn 的逐方块覆盖（Blocks.never / Blocks.always /
// ICE / MAGMA_BLOCK / 树叶）。返回 `std::nullopt` 表示没有显式覆盖，
// 调用方需按默认规则（faceSturdy(UP) && lightEmission < 14）判定。
// 抽出成共用函数是为了让 World（运行期）与 WorldGenRegion（生成期）两条路径
// 共用同一份 26.1 逐方块表，避免出现第二份会漂移的副本。
std::optional<bool> explicitIsValidSpawn(const BlockState &state,
                                         const EntityType &type) {
  const Block &block = state.block();
  // Blocks.never（逐一对照 26.1 Blocks.java 的 .isValidSpawn(Blocks::never)）：
  // BEDROCK / GLASS / MOVING_PISTON / BARRIER / CHORUS_FLOWER / SCAFFOLDING /
  // TINTED_GLASS / 全部 16 色染色玻璃 / 全部 8 种铜格栅 / 全部 21 种活板门
  // （含 IRON_TRAPDOOR 与 8 种铜活板门）。
  // 注：FIREFLY_BUSH 在 26.1 没有显式覆盖，它靠 noCollision 让默认规则返回 false
  // （这里同样走默认分支，不额外特判）。
  if (block.is(Blocks::BEDROCK) || block.is(Blocks::GLASS) ||
      block.is(Blocks::MOVING_PISTON) || block.is(Blocks::BARRIER) ||
      block.is(Blocks::CHORUS_FLOWER) || block.is(Blocks::SCAFFOLDING) ||
      block.is(Blocks::TINTED_GLASS) || isCopperGrate(block) ||
      isStainedGlass(block) || block.isTrapdoor())
    return false;
  // Blocks.always：SOUL_SAND / CARVED_PUMPKIN / JACK_O_LANTERN / REDSTONE_LAMP / MUD。
  if (block.is(Blocks::SOUL_SAND) || block.is(Blocks::CARVED_PUMPKIN) ||
      block.is(Blocks::JACK_O_LANTERN) || block.is(Blocks::REDSTONE_LAMP) ||
      block.is(Blocks::MUD))
    return true;
  // ICE / FROSTED_ICE：只允许 polar_bear。
  if (block.is(Blocks::ICE) || block.is(Blocks::FROSTED_ICE))
    return type.name == "minecraft:polar_bear";
  // MAGMA_BLOCK：只允许 fireImmune。
  if (block.is(Blocks::MAGMA_BLOCK))
    return type.fireImmune;
  // Blocks.leavesProperties 与 CHERRY_LEAVES / PALE_OAK_LEAVES 的显式覆盖都是
  // ocelotOrParrot：因此 26.1 中「全部树叶」都只允许豹猫与鹦鹉，不是「一律拒绝」。
  if (block.isLeaves())
    return type.name == "minecraft:ocelot" || type.name == "minecraft:parrot";
  return std::nullopt;
}
} // namespace

bool stateIsValidSpawn(const BlockState &state, World &world, Pos pos,
                       const EntityType &type) {
  if (const std::optional<bool> explicitValue =
          explicitIsValidSpawn(state, type))
    return *explicitValue;
  // 默认规则（BlockBehaviour.java:959-960）。
  if (!faceSturdy(world, pos, state, Direction::Up))
    return false;
  return lightPropertiesOf(state).emission < 14;
}

bool stateIsValidSpawnInRegion(const WorldGenRegion &region, Pos pos,
                               const BlockState &state, const EntityType &type) {
  (void)region;
  (void)pos;
  if (const std::optional<bool> explicitValue =
          explicitIsValidSpawn(state, type))
    return *explicitValue;
  // 生成期不存在 MOVING_PISTON：位置敏感的动态支撑形状退化为静态形状判定，
  // 与本仓库世界生成期其它 `faceSturdy` 调用点保持一致。
  if (!faceSturdy(state, Direction::Up))
    return false;
  return lightPropertiesOf(state).emission < 14;
}

bool isBurningBlockWithWorld(const World *world, const BlockState &state) {
  // NodeEvaluator.isBurningBlock：BlockTags.FIRE || LAVA || MAGMA_BLOCK ||
  // CampfireBlock.isLitCampfire || LAVA_CAULDRON。
  const bool isFire = world != nullptr
                          ? world->hasTag(state, BlockTag::Fire)
                          : vanillaTagBundle()->hasTag(state, BlockTag::Fire);
  if (isFire)
    return true;
  const Block &block = state.block();
  if (block.is(Blocks::LAVA) || block.is(Blocks::MAGMA_BLOCK) ||
      block.is(Blocks::LAVA_CAULDRON))
    return true;
  if (block.is(Blocks::CAMPFIRE) || block.is(Blocks::SOUL_CAMPFIRE))
    return litOf(state);
  return false;
}

bool isBurningBlock(const BlockState &state) {
  return isBurningBlockWithWorld(nullptr, state);
}

bool entityTypeIsBlockDangerousWithWorld(const World *world,
                                         const EntityType &type,
                                         const BlockState &state) {
  if (!type.immuneTo.empty() && type.isImmuneToBlock(state.name()))
    return false;
  if (!type.fireImmune && isBurningBlockWithWorld(world, state))
    return true;
  return state.is(Blocks::WITHER_ROSE) || state.is(Blocks::SWEET_BERRY_BUSH) ||
         state.is(Blocks::CACTUS) || state.is(Blocks::POWDER_SNOW);
}

bool entityTypeIsBlockDangerous(const EntityType &type,
                                const BlockState &state) {
  return entityTypeIsBlockDangerousWithWorld(nullptr, type, state);
}

bool isValidEmptySpawnBlock(World &world, Pos pos, const BlockState &state,
                            const FluidState &fluid, const EntityType &type) {
  if (isCollisionShapeFullBlock(world, pos, state))
    return false;
  if (isSignalSourceForSpawning(world, state))
    return false;
  if (!fluid.isEmpty())
    return false;
  if (world.hasTag(state, BlockTag::PreventMobSpawningInside))
    return false;
  return !entityTypeIsBlockDangerousWithWorld(&world, type, state);
}

bool isSpawnPositionOk(World &world, Pos pos, const EntityType &type,
                       const LocalSectionCache<3, 2, 3> *cache) {
  const SpawnPlacementType placement =
      SpawnPlacements::instance().placementType(type);
  if (placement != SpawnPlacementType::NoRestrictions &&
      !world.worldBorder().isWithinBounds(pos)) {
    return false;
  }
  switch (placement) {
  case SpawnPlacementType::NoRestrictions:
    return true;
  case SpawnPlacementType::InWater: {
    const Pos above{pos.x, pos.y + 1, pos.z};
    return fluidHasTag(spawnFluidStateAtCached(world, cache, pos).getType(),
                       FluidTag::Water) &&
           !isRedstoneConductor(readBlockCached(world, cache, above));
  }
  case SpawnPlacementType::InLava:
    return fluidHasTag(spawnFluidStateAtCached(world, cache, pos).getType(),
                       FluidTag::Lava);
  case SpawnPlacementType::OnGround: {
    const Pos above{pos.x, pos.y + 1, pos.z};
    const Pos below{pos.x, pos.y - 1, pos.z};
    const BlockState belowState = readBlockCached(world, cache, below);
    if (!stateIsValidSpawn(belowState, world, below, type))
      return false;
    const BlockState posState = readBlockCached(world, cache, pos);
    if (!isValidEmptySpawnBlock(world, pos, posState,
                                fluidStateFromBlock(posState), type))
      return false;
    const BlockState aboveState = readBlockCached(world, cache, above);
    return isValidEmptySpawnBlock(world, above, aboveState,
                                  fluidStateFromBlock(aboveState), type);
  }
  }
  return false;
}

bool isSpawnPositionOk(World &world, Pos pos, const EntityType &type) {
  return isSpawnPositionOk(world, pos, type, nullptr);
}

Pos adjustSpawnPosition(World &world, Pos pos, const EntityType &type) {
  if (SpawnPlacements::instance().placementType(type) !=
      SpawnPlacementType::OnGround)
    return pos;
  const Pos below{pos.x, pos.y - 1, pos.z};
  // BlockState.isPathfindable(PathComputationType.LAND) 的默认实现是 !blocksMotion()。
  return stateBlocksMotion(world.getBlock(below)) ? pos : below;
}

// ---------------------------------------------------------------------------
// 生成期（WorldGenRegion）判定入口（S-3）
// ---------------------------------------------------------------------------
namespace {

// 对应 `Level.getFluidState(pos)`（含 26.1 SimpleWaterloggedBlock 分支），区域版。
FluidState spawnRegionFluidState(const WorldGenRegion &region, Pos pos) {
  const BlockState state = region.getBlock(pos);
  if (state.isAir())
    return FluidState{};
  if (waterloggedOf(state))
    return FluidState(Fluids::water(), 8, false);
  return fluidStateOf(state);
}

// 26.1 BlockBehaviour.isSignalSource 的覆写清单，区域版。
// 与 `isSignalSourceForSpawning(World&, state)` 的唯一区别是不再经由
// `isRedstoneSignalSource(World&, ...)`（它需要 world.wireShouldSignal() 调试开关）；
// 26.1 的 `RedStoneWireBlock.isSignalSource` 恒为 true，因此这里直接返回 true。
bool isSignalSourceForSpawningInRegion(const BlockState &state) {
  const Block &block = state.block();
  return block.is(Blocks::JUKEBOX) || block.is(Blocks::LIGHTNING_ROD) ||
         block.is(Blocks::SCULK_SENSOR) || block.is(Blocks::REDSTONE_WIRE) ||
         block.is(Blocks::REDSTONE_BLOCK) ||
         block.is(Blocks::REDSTONE_TORCH) ||
         block.is(Blocks::REDSTONE_WALL_TORCH) ||
         block.is(Blocks::REPEATER) || block.is(Blocks::COMPARATOR) ||
         block.is(Blocks::OBSERVER) || block.is(Blocks::LEVER) ||
         block.is(Blocks::DAYLIGHT_DETECTOR) ||
         block.is(Blocks::DETECTOR_RAIL) || block.is(Blocks::LECTERN) ||
         block.is(Blocks::TARGET) || block.is(Blocks::TRAPPED_CHEST) ||
         block.is(Blocks::TRIPWIRE_HOOK) || block.isPressurePlate() ||
         block.isButton();
}

bool isCollisionShapeFullBlockInRegion(const BlockState &state) {
  // 生成期没有 MOVING_PISTON（它的全碰撞是位置敏感的），直接走编译期形状分类。
  return stateCollisionKindId(state.id()) == BlockCollisionKind::FullCube;
}

// 生成期方块标签：worker 上没有数据包级别（World）的标签快照，只能使用
// 编译期内置的 26.1 BlockTags 快照。已知差异记录在 docs/spawn 的 S-3 章节。
// TODO(S-4): 若数据包方块标签需要影响生成期刷怪，必须把标签快照做成可跨线程只读
// 传递的不可变对象，由主线程在启动 worker 前交给 `WorldGenRegion`。
bool regionBlockTagged(const BlockState &state, std::string_view tag) {
  return vanillaTagBundle()->blocks.contains(tag, state.block().index()).value_or(false);
}

bool regionBelowHasTag(const WorldGenRegion &region, Pos pos,
                       std::string_view tag) {
  return regionBlockTagged(region.getBlock(Pos{pos.x, pos.y - 1, pos.z}), tag);
}

bool regionBrightEnoughToSpawn(const WorldGenRegion &region,
                               EntitySpawnReason reason, Pos pos) {
  // Animal.isBrightEnoughToSpawn = getRawBrightness(pos, 0) > 8。
  return entitySpawnReasonIgnoresLightRequirements(reason) ||
         region.maxLocalRawBrightness(pos, 0) > 8;
}

bool isValidEmptySpawnBlockInRegion(const WorldGenRegion &region, Pos pos,
                                    const BlockState &state,
                                    const FluidState &fluid,
                                    const EntityType &type) {
  (void)region;
  (void)pos;
  if (isCollisionShapeFullBlockInRegion(state))
    return false;
  if (isSignalSourceForSpawningInRegion(state))
    return false;
  if (!fluid.isEmpty())
    return false;
  if (regionBlockTagged(state, "minecraft:prevent_mob_spawning_inside"))
    return false;
  return !entityTypeIsBlockDangerous(type, state);
}

} // namespace

bool isSpawnPositionOkInRegion(const WorldGenRegion &region, Pos pos,
                               const EntityType &type) {
  return isSpawnPositionOkInRegion(region, pos, type, {});
}

bool isSpawnPositionOkInRegion(const WorldGenRegion &region, Pos pos,
                               const EntityType &type,
                               const worldgen::WorldGenRegionBorder &border) {
  const SpawnPlacementType placement =
      SpawnPlacements::instance().placementType(type);
  if (placement == SpawnPlacementType::NoRestrictions)
    return true;
  if (!border.isWithinBounds(pos))
    return false;
  if (placement == SpawnPlacementType::InWater) {
    const Pos above{pos.x, pos.y + 1, pos.z};
    return fluidHasTag(spawnRegionFluidState(region, pos).getType(),
                       FluidTag::Water) &&
           !isRedstoneConductor(region.getBlock(above));
  }
  if (placement == SpawnPlacementType::InLava) {
    return fluidHasTag(spawnRegionFluidState(region, pos).getType(),
                       FluidTag::Lava);
  }
  if (placement == SpawnPlacementType::OnGround) {
    const Pos above{pos.x, pos.y + 1, pos.z};
    const Pos below{pos.x, pos.y - 1, pos.z};
    const BlockState belowState = region.getBlock(below);
    if (!stateIsValidSpawnInRegion(region, below, belowState, type))
      return false;
    return isValidEmptySpawnBlockInRegion(
               region, pos, region.getBlock(pos),
               spawnRegionFluidState(region, pos), type) &&
           isValidEmptySpawnBlockInRegion(
               region, above, region.getBlock(above),
               spawnRegionFluidState(region, above), type);
  }
  return false;
}

Pos adjustSpawnPositionInRegion(const WorldGenRegion &region, Pos pos,
                                const EntityType &type) {
  if (SpawnPlacements::instance().placementType(type) !=
      SpawnPlacementType::OnGround)
    return pos;
  const Pos below{pos.x, pos.y - 1, pos.z};
  return stateBlocksMotion(region.getBlock(below)) ? pos : below;
}

bool spawnCheckSpawnRulesInRegion(
    const EntityType &type, const WorldGenRegion &region,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, Random &random) {
  return SpawnPlacements::instance().checkSpawnRulesInRegion(
      type, region, registries, reason, pos, random);
}

bool isDarkEnoughToSpawn(World &world, Pos pos, Random &random) {
  if (skyLightAt(world, pos) > random.nextInt(32))
    return false;
  const int blockLightLimit =
      world.dimension().monsterSettings.monsterSpawnBlockLightLimit;
  if (blockLightLimit < 15 && blockLightAt(world, pos) > blockLightLimit)
    return false;
  const int brightness =
      world.weather().thundering ? world.maxLocalRawBrightness(pos, 10)
                       : world.maxLocalRawBrightness(pos);
  return brightness <=
         world.dimension().monsterSettings.monsterSpawnLightTest.sample(random);
}

bool checkMobSpawnRules(const EntityType &type, World &world,
                        EntitySpawnReason reason, Pos pos) {
  return checkMobSpawnRulesImpl(type, world, reason, pos, nullptr);
}

bool checkMonsterSpawnRules(const EntityType &type, World &world,
                            const worldgen::WorldgenRegistries *registries,
                            EntitySpawnReason reason, Pos pos, Random &random) {
  return checkMonsterSpawnRulesImpl(type, world, registries, reason, pos,
                                    random, nullptr);
}

bool checkAnyLightMonsterSpawnRules(
    const EntityType &type, World &world,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, Random &random) {
  return checkAnyLightMonsterSpawnRulesImpl(type, world, registries, reason,
                                            pos, random, nullptr);
}

bool checkSurfaceMonstersSpawnRules(
    const EntityType &type, World &world,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, Random &random) {
  return checkSurfaceMonstersSpawnRulesImpl(type, world, registries, reason,
                                            pos, random, nullptr);
}

bool checkAnimalSpawnRules(const EntityType &, World &world,
                           const worldgen::WorldgenRegistries *,
                           EntitySpawnReason reason, Pos pos, Random &) {
  return belowHasTag(world, pos, "minecraft:animals_spawnable_on") &&
         brightEnoughToSpawn(world, reason, pos);
}

bool isSlimeChunk(std::int64_t worldSeed, int chunkX, int chunkZ) {
  // Sign-extend each Java int result before the long operations.
  const auto widen = [](std::uint32_t value) {
    return static_cast<std::uint64_t>(static_cast<std::int32_t>(value));
  };
  const std::uint32_t x = static_cast<std::uint32_t>(chunkX);
  const std::uint32_t z = static_cast<std::uint32_t>(chunkZ);
  const std::uint64_t mixed =
      (static_cast<std::uint64_t>(worldSeed) + widen(x * x * 0x4c1906u) +
       widen(x * 0x5ac0dbu) + widen(z * z) * 0x4307a7ULL +
       widen(z * 0x5f24fu)) ^
      0x3ad8025fULL;
  worldgen::LegacyRandomSource random(static_cast<std::int64_t>(mixed));
  return random.nextInt(10) == 0;
}

// ---- SpawnPlacements 注册表 ----

SpawnPlacements::SpawnPlacements() {
  const auto add = [this](std::string_view id, SpawnPlacementType placement,
                          SpawnRule rule,
                          HeightmapType heightmap =
                              HeightmapType::MotionBlockingNoLeaves,
                          SpawnRegionRule regionRule =
                              SpawnRegionRule::Unavailable,
                          std::string_view spawnableTag = {},
                          SpawnRuleCached cachedRule = nullptr) {
    entries_.push_back(SpawnPlacementEntry{id, placement, heightmap, rule,
                                           cachedRule, false, regionRule,
                                           spawnableTag});
  };
  const auto addCached =
      [this](std::string_view id, SpawnPlacementType placement,
             SpawnRuleCached cachedRule, SpawnRule uncachedRule,
             HeightmapType heightmap = HeightmapType::MotionBlockingNoLeaves,
             SpawnRegionRule regionRule = SpawnRegionRule::Unavailable,
             std::string_view spawnableTag = {}) {
        entries_.push_back(SpawnPlacementEntry{
            id, placement, heightmap, uncachedRule, cachedRule, false,
            regionRule, spawnableTag});
      };
  const SpawnPlacementType ground = SpawnPlacementType::OnGround;
  const SpawnPlacementType water = SpawnPlacementType::InWater;
  const SpawnPlacementType none = SpawnPlacementType::NoRestrictions;

  // 26.1 SpawnPlacements 静态块中落在 S-1 白名单（55 种）内的全部注册项。
  // 逐品种谓词全部已移植，因此没有 placeholder 条目；未实现项若出现，
  // 必须显式登记 checkMobSpawnRules 基线并标 placeholder=true（见头文件说明）。
  add("minecraft:armadillo", ground,
      [](const EntityType &, World &w, const worldgen::WorldgenRegistries *,
         EntitySpawnReason s, Pos p, Random &) {
        return belowHasTag(w, p, "minecraft:armadillo_spawnable_on") &&
               brightEnoughToSpawn(w, s, p);
      },
      HeightmapType::MotionBlockingNoLeaves,
      SpawnRegionRule::TagAndBrightness, "minecraft:armadillo_spawnable_on");
  addCached("minecraft:axolotl", water, ruleAxolotl,
            uncachedRuleThunk<ruleAxolotl>);
  addCached("minecraft:bat", ground, ruleBat, uncachedRuleThunk<ruleBat>);
  addCached("minecraft:blaze", ground, checkAnyLightMonsterSpawnRulesImpl,
            checkAnyLightMonsterSpawnRules);
  addCached("minecraft:bogged", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:breeze", ground, checkAnyLightMonsterSpawnRulesImpl,
            checkAnyLightMonsterSpawnRules);
  add("minecraft:camel", ground,
      [](const EntityType &, World &w, const worldgen::WorldgenRegistries *,
         EntitySpawnReason s, Pos p, Random &) {
        return belowHasTag(w, p, "minecraft:camels_spawnable_on") &&
               brightEnoughToSpawn(w, s, p);
      },
      HeightmapType::MotionBlockingNoLeaves,
      SpawnRegionRule::TagAndBrightness, "minecraft:camels_spawnable_on");
  addCached("minecraft:cat", ground, ruleAnimal, uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:cave_spider", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:chicken", ground, ruleAnimal,
            uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:cod", water, ruleSurfaceWaterAnimal,
            uncachedRuleThunk<ruleSurfaceWaterAnimal>);
  addCached("minecraft:copper_golem", ground, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:cow", ground, ruleAnimal, uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:creeper", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:dolphin", water, ruleSurfaceWaterAnimal,
            uncachedRuleThunk<ruleSurfaceWaterAnimal>);
  addCached("minecraft:donkey", ground, ruleAnimal,
            uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:drowned", water, ruleDrowned,
            uncachedRuleThunk<ruleDrowned>);
  addCached("minecraft:elder_guardian", water, ruleGuardian,
            uncachedRuleThunk<ruleGuardian>);
  addCached("minecraft:ender_dragon", ground, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:enderman", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:endermite", ground, ruleEndermite,
            uncachedRuleThunk<ruleEndermite>);
  add("minecraft:fox", none,
      [](const EntityType &, World &w, const worldgen::WorldgenRegistries *,
         EntitySpawnReason s, Pos p, Random &) {
        return belowHasTag(w, p, "minecraft:foxes_spawnable_on") &&
               brightEnoughToSpawn(w, s, p);
      },
      HeightmapType::MotionBlockingNoLeaves,
      SpawnRegionRule::TagAndBrightness, "minecraft:foxes_spawnable_on");
  add("minecraft:frog", ground,
      [](const EntityType &, World &w, const worldgen::WorldgenRegistries *,
         EntitySpawnReason s, Pos p, Random &) {
        return belowHasTag(w, p, "minecraft:frogs_spawnable_on") &&
               brightEnoughToSpawn(w, s, p);
      },
      HeightmapType::MotionBlockingNoLeaves,
      SpawnRegionRule::TagAndBrightness, "minecraft:frogs_spawnable_on");
  addCached("minecraft:ghast", ground, ruleGhast,
            uncachedRuleThunk<ruleGhast>);
  addCached("minecraft:glow_squid", water, ruleGlowSquid,
            uncachedRuleThunk<ruleGlowSquid>);
  add("minecraft:goat", ground,
      [](const EntityType &, World &w, const worldgen::WorldgenRegistries *,
         EntitySpawnReason s, Pos p, Random &) {
        return belowHasTag(w, p, "minecraft:goats_spawnable_on") &&
               brightEnoughToSpawn(w, s, p);
      },
      HeightmapType::MotionBlockingNoLeaves,
      SpawnRegionRule::TagAndBrightness, "minecraft:goats_spawnable_on");
  addCached("minecraft:guardian", water, ruleGuardian,
            uncachedRuleThunk<ruleGuardian>);
  addCached("minecraft:hoglin", ground, rulePiglin,
            uncachedRuleThunk<rulePiglin>);
  addCached("minecraft:horse", ground, ruleAnimal,
            uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:husk", ground, checkSurfaceMonstersSpawnRulesImpl,
            checkSurfaceMonstersSpawnRules);
  addCached("minecraft:iron_golem", ground, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:llama", ground, ruleAnimal,
            uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:magma_cube", ground, ruleMagmaCube,
            uncachedRuleThunk<ruleMagmaCube>);
  addCached("minecraft:mooshroom", ground, ruleMushroomCow,
            uncachedRuleThunk<ruleMushroomCow>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness,
            "minecraft:mooshrooms_spawnable_on");
  addCached("minecraft:nautilus", water, ruleNautilus,
            uncachedRuleThunk<ruleNautilus>);
  // 26.1 把 Ocelot / Parrot 的 heightmap 显式注册为 MOTION_BLOCKING（含树叶）。
  addCached("minecraft:ocelot", ground, ruleOcelot,
            uncachedRuleThunk<ruleOcelot>, HeightmapType::MotionBlocking,
            SpawnRegionRule::Ocelot);
  addCached("minecraft:panda", none, ruleAnimal,
            uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:parched", ground, checkSurfaceMonstersSpawnRulesImpl,
            checkSurfaceMonstersSpawnRules);
  add("minecraft:parrot", ground,
      [](const EntityType &, World &w, const worldgen::WorldgenRegistries *,
         EntitySpawnReason s, Pos p, Random &) {
        return belowHasTag(w, p, "minecraft:parrots_spawnable_on") &&
               brightEnoughToSpawn(w, s, p);
      },
      HeightmapType::MotionBlocking, SpawnRegionRule::TagAndBrightness,
      "minecraft:parrots_spawnable_on");
  addCached("minecraft:pig", ground, ruleAnimal, uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:phantom", none, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:piglin", ground, rulePiglin,
            uncachedRuleThunk<rulePiglin>);
  addCached("minecraft:piglin_brute", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:pillager", ground, rulePatrollingMonster,
            uncachedRuleThunk<rulePatrollingMonster>);
  addCached("minecraft:polar_bear", ground, rulePolarBear,
            uncachedRuleThunk<rulePolarBear>,
            HeightmapType::MotionBlockingNoLeaves, SpawnRegionRule::PolarBear);
  addCached("minecraft:pufferfish", water, ruleSurfaceWaterAnimal,
            uncachedRuleThunk<ruleSurfaceWaterAnimal>);
  add("minecraft:rabbit", ground,
      [](const EntityType &, World &w, const worldgen::WorldgenRegistries *,
         EntitySpawnReason s, Pos p, Random &) {
        return belowHasTag(w, p, "minecraft:rabbits_spawnable_on") &&
               brightEnoughToSpawn(w, s, p);
      },
      HeightmapType::MotionBlockingNoLeaves,
      SpawnRegionRule::TagAndBrightness, "minecraft:rabbits_spawnable_on");
  addCached("minecraft:salmon", water, ruleSurfaceWaterAnimal,
            uncachedRuleThunk<ruleSurfaceWaterAnimal>);
  addCached("minecraft:sheep", ground, ruleAnimal,
            uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:shulker", none, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:skeleton", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:slime", ground, ruleSlime,
            uncachedRuleThunk<ruleSlime>);
  addCached("minecraft:snow_golem", ground, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:spider", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:squid", water, ruleSurfaceWaterAnimal,
            uncachedRuleThunk<ruleSurfaceWaterAnimal>);
  addCached("minecraft:stray", ground, ruleStray,
            uncachedRuleThunk<ruleStray>);
  addCached("minecraft:strider", SpawnPlacementType::InLava, ruleStrider,
            uncachedRuleThunk<ruleStrider>,
            HeightmapType::MotionBlockingNoLeaves, SpawnRegionRule::Strider);
  addCached("minecraft:trader_llama", none, ruleAnimal,
            uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:tropical_fish", water, ruleTropicalFish,
            uncachedRuleThunk<ruleTropicalFish>);
  addCached("minecraft:turtle", ground, ruleTurtle,
            uncachedRuleThunk<ruleTurtle>,
            HeightmapType::MotionBlockingNoLeaves, SpawnRegionRule::Turtle);
  addCached("minecraft:villager", ground, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:wandering_trader", ground, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:warden", none, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:witch", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:wither", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:wither_skeleton", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  add("minecraft:wolf", ground,
      [](const EntityType &, World &w, const worldgen::WorldgenRegistries *,
         EntitySpawnReason s, Pos p, Random &) {
        return belowHasTag(w, p, "minecraft:wolves_spawnable_on") &&
               brightEnoughToSpawn(w, s, p);
      },
      HeightmapType::MotionBlockingNoLeaves,
      SpawnRegionRule::TagAndBrightness, "minecraft:wolves_spawnable_on");
  addCached("minecraft:zombie", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:zombie_horse", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:zombie_villager", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:zombified_piglin", ground, ruleZombifiedPiglin,
            uncachedRuleThunk<ruleZombifiedPiglin>);
  // Wave 1B
  addCached("minecraft:creaking", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:giant", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:silverfish", ground, ruleEndermite,
            uncachedRuleThunk<ruleEndermite>);
  addCached("minecraft:zoglin", ground, checkAnyLightMonsterSpawnRulesImpl,
            checkAnyLightMonsterSpawnRules);
  // Wave 1C
  addCached("minecraft:allay", none, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:bee", none, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:camel_husk", ground, checkSurfaceMonstersSpawnRulesImpl,
            checkSurfaceMonstersSpawnRules);
  addCached("minecraft:happy_ghast", ground, ruleAnimal,
            uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  addCached("minecraft:mule", ground, ruleAnimal, uncachedRuleThunk<ruleAnimal>,
            HeightmapType::MotionBlockingNoLeaves,
            SpawnRegionRule::TagAndBrightness, "minecraft:animals_spawnable_on");
  add("minecraft:skeleton_horse", ground,
      [](const EntityType &t, World &w, const worldgen::WorldgenRegistries *r,
         EntitySpawnReason s, Pos p, Random &rng) {
        if (!isSpawnerReason(s))
          return ruleAnimal(t, w, r, s, p, rng, nullptr);
        return entitySpawnReasonIgnoresLightRequirements(s) ||
               brightEnoughToSpawn(w, s, p);
      });
  addCached("minecraft:sniffer", none, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:tadpole", none, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  addCached("minecraft:zombie_nautilus", none, ruleMobFallback,
            uncachedRuleThunk<ruleMobFallback>);
  // Stage 2 (Illagers / Vex / Ravager)
  addCached("minecraft:evoker", none, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:illusioner", none, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:ravager", ground, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:vex", none, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  addCached("minecraft:vindicator", none, checkMonsterSpawnRulesImpl,
            checkMonsterSpawnRules);
  std::sort(entries_.begin(), entries_.end(),
            [](const SpawnPlacementEntry &a, const SpawnPlacementEntry &b) {
              return a.typeId < b.typeId;
            });
}

const SpawnPlacements &SpawnPlacements::instance() {
  static const SpawnPlacements kInstance;
  return kInstance;
}

const SpawnPlacementEntry *
SpawnPlacements::find(std::string_view typeId) const {
  const auto it = std::lower_bound(
      entries_.begin(), entries_.end(), typeId,
      [](const SpawnPlacementEntry &entry, std::string_view value) {
        return entry.typeId < value;
      });
  if (it == entries_.end() || it->typeId != typeId)
    return nullptr;
  return &*it;
}

SpawnPlacementType SpawnPlacements::placementType(const EntityType &type) const {
  const SpawnPlacementEntry *entry = find(type.name);
  return entry ? entry->placementType : SpawnPlacementType::NoRestrictions;
}

HeightmapType SpawnPlacements::heightmapType(const EntityType &type) const {
  const SpawnPlacementEntry *entry = find(type.name);
  return entry ? entry->heightmap : HeightmapType::MotionBlockingNoLeaves;
}

bool SpawnPlacements::checkSpawnRules(
    const EntityType &type, World &world,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, Random &random, const LocalSectionCache<3, 2, 3> *cache) const {
  const SpawnPlacementEntry *entry = find(type.name);
  if (entry == nullptr)
    return true;
  if (cache != nullptr && entry->cachedRule != nullptr)
    return entry->cachedRule(type, world, registries, reason, pos, random,
                             cache);
  if (cache != nullptr && entry->regionRule == SpawnRegionRule::TagAndBrightness &&
      !entry->spawnableTag.empty())
    return belowHasTagCached(world, cache, pos, entry->spawnableTag) &&
           brightEnoughToSpawn(world, reason, pos);
  if (entry->rule == nullptr)
    return true;
  return entry->rule(type, world, registries, reason, pos, random);
}

bool SpawnPlacements::checkSpawnRules(
    const EntityType &type, World &world,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, Random &random) const {
  return checkSpawnRules(type, world, registries, reason, pos, random, nullptr);
}

bool SpawnPlacements::checkSpawnRules(const EntityType &type, World &world,
                                      EntitySpawnReason reason, Pos pos) const {
  return checkSpawnRules(type, world, nullptr, reason, pos, world.random);
}

namespace {

template <typename Rng>
bool checkRegionSpawnRules(
    const SpawnPlacementEntry *entry, const worldgen::WorldGenRegion &region,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, Rng &random) {
  // 原版 `SpawnPlacements.checkSpawnRules` 的 `data == null` 分支返回 true。
  if (entry == nullptr)
    return true;
  switch (entry->regionRule) {
  case SpawnRegionRule::AlwaysTrue:
    return true;
  case SpawnRegionRule::Unavailable:
    // 依赖 World 运行期状态（难度/光照引擎/结构管理器/数据包方块标签）的谓词在
    // 生成期不可用：显式拒绝，绝不返回 true 越权刷怪。26.1 自带的 CREATURE 表
    // 只含动物类谓词，因此正常资产不会走到这里（数据包例外）。
    return false;
  case SpawnRegionRule::TagAndBrightness:
    return regionBelowHasTag(region, pos, entry->spawnableTag) &&
           regionBrightEnoughToSpawn(region, reason, pos);
  case SpawnRegionRule::TagOnly:
    return regionBelowHasTag(region, pos, entry->spawnableTag);
  case SpawnRegionRule::PolarBear: {
    const bool alternateBiome =
        registries != nullptr &&
        registries->biomeMatches(
            region.getBiome(pos),
            "#minecraft:polar_bears_spawn_on_alternate_blocks");
    const bool brightEnough = regionBrightEnoughToSpawn(region, reason, pos);
    return alternateBiome
               ? brightEnough &&
                     regionBelowHasTag(
                         region, pos,
                         "minecraft:polar_bears_spawnable_on_alternate")
               : brightEnough &&
                     regionBelowHasTag(region, pos,
                                       "minecraft:animals_spawnable_on");
  }
  case SpawnRegionRule::Turtle:
    return pos.y < region.seaLevel() + 4 &&
           regionBelowHasTag(region, pos, "minecraft:sand") &&
           regionBrightEnoughToSpawn(region, reason, pos);
  case SpawnRegionRule::Strider: {
    Pos checkPos = pos;
    do {
      checkPos.y += 1;
    } while (checkPos.y < region.maxY() &&
             fluidHasTag(spawnRegionFluidState(region, checkPos).getType(),
                         FluidTag::Lava));
    return region.getBlock(checkPos).isAir();
  }
  case SpawnRegionRule::Ocelot:
    return random.nextInt(3) != 0;
  }
  return false;
}

} // namespace

bool SpawnPlacements::checkSpawnRulesInRegion(
    const EntityType &type, const worldgen::WorldGenRegion &region,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, Random &random) const {
  return checkRegionSpawnRules(find(type), region, registries, reason,
                               pos, random);
}

bool spawnCheckSpawnRulesInRegion(
    const EntityType &type, const WorldGenRegion &region,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, worldgen::RandomSource &random) {
  return checkRegionSpawnRules(SpawnPlacements::instance().find(type),
                               region, registries, reason, pos, random);
}

bool spawnCheckSpawnRules(const EntityType &type, World &world,
                          const worldgen::WorldgenRegistries *registries,
                          EntitySpawnReason reason, Pos pos, Random &random,
                          const LocalSectionCache<3, 2, 3> *cache) {
  return SpawnPlacements::instance().checkSpawnRules(type, world, registries,
                                                     reason, pos, random, cache);
}

bool spawnCheckSpawnRules(const EntityType &type, World &world,
                          const worldgen::WorldgenRegistries *registries,
                          EntitySpawnReason reason, Pos pos, Random &random) {
  return SpawnPlacements::instance().checkSpawnRules(type, world, registries,
                                                     reason, pos, random,
                                                     nullptr);
}

HeightmapType spawnHeightmapType(const EntityType &type) {
  return SpawnPlacements::instance().heightmapType(type);
}

int spawnClusterSize(const EntityType &type) {
  // 单一事实源：与 `Mob::getMaxSpawnClusterSize()` 共享 `MobTypeSpec` 表。
  const MobTypeSpec *spec = findMobTypeSpec(type.name);
  return spec ? spec->maxSpawnClusterSize : 4;
}

} // namespace tuff
