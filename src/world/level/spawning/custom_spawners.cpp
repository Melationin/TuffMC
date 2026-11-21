// S-5：26.1 主世界 CustomSpawner 与 World::tickCustomSpawners 实现。
// 逐条对照（只读 26.1 Java 源码）：
//   * world/entity/npc/wanderingtrader/WanderingTraderSpawner.java
//   * world/level/levelgen/PatrolSpawner.java
//   * world/level/levelgen/PhantomSpawner.java
//   * world/entity/npc/CatSpawner.java
//   * world/entity/ai/village/VillageSiege.java
//   * server/level/ServerChunkCache.java:372-411（customSpawners 在随机刻之后）
//
// 未实现项全部显式 TODO(S-5) 并写入 docs/spawn/mob_spawning_implementation.md。

#include "redstone/world/level/spawning/custom_spawners.hpp"

#include "redstone/world/level/engine.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/level/poi.hpp"
#include "redstone/core/shapes.hpp"
#include "redstone/world/level/spawning/mobs_at.hpp"
#include "redstone/world/levelgen/noise_router.hpp"
#include "redstone/world/level/spawning/spawn_placement.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace redstone::worldgen {
namespace {

const EntityType *typeOrNull(std::string_view id) {
  return entityType(std::string(id));
}

Pos blockPositionOf(const Entity &entity) {
  return Pos{static_cast<int>(std::floor(entity.position.x)),
             static_cast<int>(std::floor(entity.position.y)),
             static_cast<int>(std::floor(entity.position.z))};
}

bool isAlivePlayer(const std::shared_ptr<Entity> &entity) {
  return entity && !entity->isRemoved() && entity->isPlayer();
}

std::vector<Entity *> alivePlayers(World &world) {
  std::vector<Entity *> players;
  for (const auto &entity : world.entities) {
    if (isAlivePlayer(entity))
      players.push_back(entity.get());
  }
  return players;
}

bool isSpectator(const Entity &entity) {
  const auto *living = dynamic_cast<const LivingEntity *>(&entity);
  return living == nullptr || living->isSpectator();
}

Entity *randomAlivePlayer(World &world) {
  const std::vector<Entity *> players = alivePlayers(world);
  if (players.empty())
    return nullptr;
  return players[static_cast<std::size_t>(
      world.random.nextInt(static_cast<int>(players.size())))];
}

int topSpawnY(World &world, int x, int z) {
  // Level.getHeight(Types.MOTION_BLOCKING_NO_LEAVES, x, z) = firstAvailable，
  // 而 World::height 返回 highestTaken，因此 +1。
  return world.height(HeightmapType::MotionBlockingNoLeaves, x, z) + 1;
}

bool chunksLoadedAround(World &world, int centerX, int centerZ, int radius) {
  const int chunkX = centerX >> 4;
  const int chunkZ = centerZ >> 4;
  const int chunkRadius = radius >> 4;
  for (int x = chunkX - chunkRadius; x <= chunkX + chunkRadius; ++x)
    for (int z = chunkZ - chunkRadius; z <= chunkZ + chunkRadius; ++z)
      if (!world.isChunkLoaded(x, z))
        return false;
  return true;
}

// 对应 Entity.snapTo(x, y, z, yRot, xRot)。
void snapTo(Entity &entity, double x, double y, double z, float yaw) {
  entity.setPos(x, y, z);
  entity.yaw = yaw;
  entity.pitch = 0.0f;
  entity.oldYaw = yaw;
  entity.oldPitch = 0.0f;
  if (auto *living = dynamic_cast<LivingEntity *>(&entity))
    living->setYHeadRot(yaw);
}

// 对应 ServerLevel.isBrightOutside()：!hasFixedTime && skyDarken < 4。
bool isBrightOutside(const World &world) {
  return !world.dimension().hasFixedTime && world.skyDarken < 4;
}

// 对应 PoiManager.sectionsToVillage（DistanceTracker）的受限替代：
// 附近 32 格（2 个区段）内存在已占用的村庄 POI 即视为村庄。
// TODO(S-5): 接入 village DistanceTracker 后，改为真正的区段图距离。
bool isCloseToVillage(World &world, Pos pos, int sectionDistance) {
  if (sectionDistance > 6)
    return false;
  const int radius = sectionDistance * 16;
  return world.pois().countInRange(
             PoiPos{pos.x, pos.y, pos.z}, radius, kVillagePoiMask,
             PoiOccupancy::IsOccupied) > 0;
}

bool biomeHasTag(const World &world, const WorldgenRegistries *registries,
                 Pos pos, std::string_view tag) {
  if (registries == nullptr)
    return false;
  const auto tagIt = registries->biomeTags().find(tag);
  if (tagIt == registries->biomeTags().end())
    return false;
  const std::string_view biome = world.getBiome(pos);
  return std::find(tagIt->second.begin(), tagIt->second.end(), biome) !=
         tagIt->second.end();
}

bool hasEnoughSpace(World &world, Pos spawnPos) {
  // 对应 WanderingTraderSpawner.hasEnoughSpace：betweenClosed(spawnPos,
  // spawnPos.offset(1, 2, 1)) 的碰撞形状必须全为空。
  for (int x = spawnPos.x; x <= spawnPos.x + 1; ++x)
    for (int y = spawnPos.y; y <= spawnPos.y + 2; ++y)
      for (int z = spawnPos.z; z <= spawnPos.z + 1; ++z) {
        const Pos pos{x, y, z};
        if (!collisionShape(world, pos, world.getBlock(pos)).empty())
          return false;
      }
  return true;
}

bool findSpawnPositionNear(World &world, const EntityType &type, Pos reference,
                           int radius, Pos &out) {
  for (int attempt = 0; attempt < 10; ++attempt) {
    const int x = reference.x + world.random.nextInt(radius * 2) - radius;
    const int z = reference.z + world.random.nextInt(radius * 2) - radius;
    const Pos candidate{x, topSpawnY(world, x, z), z};
    if (isSpawnPositionOk(world, candidate, type)) {
      out = candidate;
      return true;
    }
  }
  return false;
}

int countCatsNear(World &world, Pos center, double horizontal, double vertical) {
  const Aabb box{static_cast<double>(center.x) - horizontal - 0.5,
                 static_cast<double>(center.y) - vertical,
                 static_cast<double>(center.z) - horizontal - 0.5,
                 static_cast<double>(center.x) + horizontal + 0.5,
                 static_cast<double>(center.y) + vertical,
                 static_cast<double>(center.z) + horizontal + 0.5};
  int count = 0;
  for (Entity *entity : world.entitiesIn(box)) {
    if (!entity || entity->isRemoved())
      continue;
    if (entity->typeName() == "minecraft:cat")
      ++count;
  }
  return count;
}

} // namespace

// ===========================================================================
// WanderingTraderSpawner
// ===========================================================================
void WanderingTraderSpawner::tick(World &world, bool spawnEnemies,
                                  CustomSpawnerStats &stats) {
  (void)spawnEnemies; // 原版该 spawner 不读取 spawnEnemies
  if (!world.spawnWanderingTraders)
    return;
  ++stats.traderTimerTicks;
  if (--tickDelay_ > 0)
    return;
  tickDelay_ = 1200;
  spawnDelay_ -= 1200;
  if (spawnDelay_ > 0)
    return;
  spawnDelay_ = 24000;
  const int chanceToSpawn = spawnChance_;
  spawnChance_ = std::clamp(spawnChance_ + 25, 25, 75);
  ++stats.traderDelayAttempts;
  if (world.random.nextInt(100) <= chanceToSpawn) {
    if (spawn(world, stats)) {
      spawnChance_ = 25;
      ++stats.traderSuccesses;
    }
  }
}

bool WanderingTraderSpawner::spawn(World &world, CustomSpawnerStats &stats) {
  const std::vector<Entity *> players = alivePlayers(world);
  if (players.empty()) {
    // 原版 getRandomPlayer() == null 时 spawn() 返回 true（视为成功），
    // 因此 spawnDelay 仍会回落、chance 会被重置；这里如实计数但不生成实体。
    ++stats.traderSkippedNoPlayer;
    return true;
  }
  Entity *player = randomAlivePlayer(world);
  if (player == nullptr) {
    ++stats.traderSkippedNoPlayer;
    return true;
  }
  if (world.random.nextInt(10) != 0)
    return false;
  ++stats.traderSpawnAttempts;

  const EntityType *traderType = typeOrNull("minecraft:wandering_trader");
  const EntityType *llamaType = typeOrNull("minecraft:trader_llama");
  if (traderType == nullptr || llamaType == nullptr) {
    // 类型注册表缺项属于构建错误，显式失败而不是静默。
    std::cerr << "redstone: custom spawner missing entity type for wandering "
                 "trader\n";
    return false;
  }

  const Pos playerPos = blockPositionOf(*player);
  Pos reference = playerPos;
  if (auto meeting = world.pois().findFirst(
          PoiPos{playerPos.x, playerPos.y, playerPos.z}, 48,
          poiTypeMask(PoiTypeId::Meeting), PoiOccupancy::Any)) {
    reference = Pos{meeting->x, meeting->y, meeting->z};
  }

  Pos spawnPos{};
  if (!findSpawnPositionNear(world, *traderType, reference, 48, spawnPos)) {
    ++stats.traderSkippedNoPosition;
    return false;
  }
  if (!hasEnoughSpace(world, spawnPos)) {
    ++stats.traderSkippedNoSpace;
    return false;
  }
  if (biomeHasTag(world, world.spawnRegistries, spawnPos,
                  "minecraft:without_wandering_trader_spawns")) {
    ++stats.traderSkippedBiome;
    return false;
  }

  std::shared_ptr<Mob> trader =
      createMob(world, "minecraft:wandering_trader");
  if (!trader)
    return false;
  snapTo(*trader, static_cast<double>(spawnPos.x) + 0.5,
         static_cast<double>(spawnPos.y),
         static_cast<double>(spawnPos.z) + 0.5,
         world.random.nextFloat() * 360.0f);
  trader->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Event);
  trader->setDespawnDelay(48000);
  // TODO(S-5): trader.setWanderTarget(referencePos) / setHomeTo(reference, 16)
  // 属于 AI 目标，本阶段没有寻路；这里只保存 despawn 计时。
  world.addEntity(trader);

  for (int i = 0; i < 2; ++i) {
    Pos llamaPos{};
    if (!findSpawnPositionNear(world, *llamaType, blockPositionOf(*trader), 4,
                               llamaPos)) {
      continue;
    }
    std::shared_ptr<Mob> llama = createMob(world, "minecraft:trader_llama");
    if (!llama)
      continue;
    snapTo(*llama, static_cast<double>(llamaPos.x) + 0.5,
           static_cast<double>(llamaPos.y),
           static_cast<double>(llamaPos.z) + 0.5,
           world.random.nextFloat() * 360.0f);
    llama->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Event);
    // 对应 setLeashedTo(trader, true)：本仓库只持久化拴绳布尔标记，绳的物理连接 TODO。
    llama->setLeashed(true);
    world.addEntity(llama);
    ++stats.traderLlamasSpawned;
  }
  return true;
}

// ===========================================================================
// PatrolSpawner
// ===========================================================================
void PatrolSpawner::tick(World &world, bool spawnEnemies,
                         CustomSpawnerStats &stats) {
  if (!spawnEnemies || !world.spawnPatrols)
    return;
  ++stats.patrolTimerTicks;
  if (--nextTick_ > 0)
    return;
  nextTick_ += 12000 + world.random.nextInt(1200);
  ++stats.patrolAttempts;
  if (!isBrightOutside(world)) {
    ++stats.patrolNotBrightRejected;
    return;
  }
  if (world.random.nextInt(5) != 0) {
    ++stats.patrolChanceRejected;
    return;
  }
  const std::vector<Entity *> players = alivePlayers(world);
  if (players.empty())
    return;
  // 源码对照：先随机选玩家，再检查 isSpectator。
  Entity *player = players[static_cast<std::size_t>(
      world.random.nextInt(static_cast<int>(players.size())))];
  if (isSpectator(*player)) {
    ++stats.patrolSpectatorRejected;
    return;
  }
  const Pos playerPos = blockPositionOf(*player);
  if (isCloseToVillage(world, playerPos, 2)) {
    ++stats.patrolVillageRejected;
    return;
  }
  const int x = (24 + world.random.nextInt(24)) *
                (world.random.nextInt(2) != 0 ? -1 : 1);
  const int z = (24 + world.random.nextInt(24)) *
                (world.random.nextInt(2) != 0 ? -1 : 1);
  Pos spawnPos{playerPos.x + x, playerPos.y, playerPos.z + z};
  if (!chunksLoadedAround(world, spawnPos.x, spawnPos.z, 10)) {
    ++stats.patrolChunksRejected;
    return;
  }
  // TODO(S-5): level.environmentAttributes().getValue(CAN_PILLAGER_PATROL_SPAWN,
  // spawnPos)。本仓库没有环境属性系统；26.1 主世界默认值为 true，因此这里按 true
  // 继续，并在 docs 中记录该前置缺失。
  const int groupSize =
      static_cast<int>(std::ceil(world.currentDifficultyAt(spawnPos)
                                     .getEffectiveDifficulty())) +
      1;
  bool spawnedAny = false;
  for (int i = 0; i < groupSize; ++i) {
    spawnPos.y = topSpawnY(world, spawnPos.x, spawnPos.z);
    if (i == 0) {
      if (!spawnPatrolMember(world, spawnPos, true, stats))
        break;
      spawnedAny = true;
    } else if (spawnPatrolMember(world, spawnPos, false, stats)) {
      spawnedAny = true;
    }
    spawnPos.x += world.random.nextInt(5) - world.random.nextInt(5);
    spawnPos.z += world.random.nextInt(5) - world.random.nextInt(5);
  }
  if (spawnedAny)
    ++stats.patrolGroupSpawned;
}

bool PatrolSpawner::spawnPatrolMember(World &world, Pos pos, bool leader,
                                      CustomSpawnerStats &stats) {
  const EntityType *pillager = typeOrNull("minecraft:pillager");
  if (pillager == nullptr)
    return false;
  const BlockState state = world.getBlock(pos);
  const FluidState fluid = spawnFluidStateAt(world, pos);
  if (!isValidEmptySpawnBlock(world, pos, state, fluid, *pillager))
    return false;
  // PatrollingMonster.checkPatrollingMonsterSpawnRules：BLOCK > 8 拒绝，
  // 然后走 checkAnyLightMonsterSpawnRules。
  if (blockLightAt(world, pos) > 8)
    return false;
  if (!checkAnyLightMonsterSpawnRules(*pillager, world, world.spawnRegistries,
                                      EntitySpawnReason::Patrol, pos,
                                      world.random))
    return false;
  std::shared_ptr<Mob> mob = createMob(world, "minecraft:pillager");
  if (!mob)
    return false;
  if (leader) {
    // TODO(S-5): mob.setPatrolLeader(true) + findPatrolTarget() + Ominous Banner。
    // 队长旗帜需要 Raid.getOminousBannerInstance 与装备持久化；本阶段不伪造。
  }
  snapTo(*mob, static_cast<double>(pos.x) + 0.5, static_cast<double>(pos.y),
         static_cast<double>(pos.z) + 0.5, world.random.nextFloat() * 360.0f);
  mob->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Patrol);
  world.addEntity(mob);
  ++stats.patrolPillagers;
  return true;
}

// ===========================================================================
// PhantomSpawner
// ===========================================================================
void PhantomSpawner::tick(World &world, bool spawnEnemies,
                          CustomSpawnerStats &stats) {
  if (!spawnEnemies || !world.spawnPhantoms)
    return;
  ++stats.phantomTimerTicks;
  if (--nextTick_ > 0)
    return;
  nextTick_ += (60 + world.random.nextInt(60)) * 20;
  ++stats.phantomAttempts;
  if (!(world.skyDarken >= 5 || !world.dimension().hasSkyLight)) {
    ++stats.phantomSkyRejected;
    return;
  }
  const EntityType *phantomType = typeOrNull("minecraft:phantom");
  if (phantomType == nullptr)
    return;
  for (const auto &entry : world.entities) {
    if (!isAlivePlayer(entry))
      continue;
    Entity &player = *entry;
    if (isSpectator(player))
      continue;
    const Pos playerPos = blockPositionOf(player);
    if (world.dimension().hasSkyLight &&
        !(playerPos.y >= world.seaLevel && canSeeSky(world, playerPos))) {
      ++stats.phantomExposureRejected;
      continue;
    }
    const DifficultyInstance difficulty = world.currentDifficultyAt(playerPos);
    if (!difficulty.isHarderThan(world.random.nextFloat() * 3.0f)) {
      ++stats.phantomDifficultyRejected;
      continue;
    }
    auto *serverPlayer = dynamic_cast<ServerPlayer *>(&player);
    if (serverPlayer == nullptr) {
      // 非 ServerPlayer 的玩家实现没有 TIME_SINCE_REST；显式跳过而不是用 0 冒充。
      ++stats.phantomTimeSinceRestRejected;
      continue;
    }
    // 对应 Mth.clamp(stats.getValue(TIME_SINCE_REST), 1, Integer.MAX_VALUE)。
    const std::int64_t raw =
        std::max<std::int64_t>(serverPlayer->timeSinceRest, 1);
    const int value = static_cast<int>(
        std::min<std::int64_t>(raw, std::numeric_limits<int>::max()));
    if (world.random.nextInt(value) < 72000) {
      ++stats.phantomTimeSinceRestRejected;
      continue;
    }
    const Pos spawnPos{
        playerPos.x - 10 + world.random.nextInt(21),
        playerPos.y + 20 + world.random.nextInt(15),
        playerPos.z - 10 + world.random.nextInt(21)};
    const BlockState state = world.getBlock(spawnPos);
    const FluidState fluid = spawnFluidStateAt(world, spawnPos);
    if (!isValidEmptySpawnBlock(world, spawnPos, state, fluid, *phantomType)) {
      ++stats.phantomBlockRejected;
      continue;
    }
    const int groupSize =
        1 + world.random.nextInt(static_cast<int>(difficulty.difficulty()) + 1);
    SpawnGroupData groupData;
    for (int i = 0; i < groupSize; ++i) {
      std::shared_ptr<Mob> phantom = createMob(world, "minecraft:phantom");
      if (!phantom)
        continue;
      snapTo(*phantom, static_cast<double>(spawnPos.x) + 0.5,
             static_cast<double>(spawnPos.y),
             static_cast<double>(spawnPos.z) + 0.5, 0.0f);
      groupData = phantom->finalizeSpawn(world, groupData,
                                         EntitySpawnReason::Natural);
      world.addEntity(phantom);
      ++stats.phantomSpawned;
    }
    ++stats.phantomGroupSpawned;
  }
}

// ===========================================================================
// CatSpawner
// ===========================================================================
void CatSpawner::tick(World &world, bool spawnEnemies,
                      CustomSpawnerStats &stats) {
  (void)spawnEnemies; // 原版 CatSpawner 不读取 spawnEnemies
  ++stats.catTimerTicks;
  if (--nextTick_ > 0)
    return;
  nextTick_ = 1200;
  ++stats.catAttempts;
  const std::vector<Entity *> players = alivePlayers(world);
  if (players.empty()) {
    ++stats.catNoPlayer;
    return;
  }
  Entity *player = players[static_cast<std::size_t>(
      world.random.nextInt(static_cast<int>(players.size())))];
  const Pos playerPos = blockPositionOf(*player);
  const int x = (8 + world.random.nextInt(24)) *
                (world.random.nextInt(2) != 0 ? -1 : 1);
  const int z = (8 + world.random.nextInt(24)) *
                (world.random.nextInt(2) != 0 ? -1 : 1);
  const Pos spawnPos{playerPos.x + x, playerPos.y, playerPos.z + z};
  if (!chunksLoadedAround(world, spawnPos.x, spawnPos.z, 10)) {
    ++stats.catChunksRejected;
    return;
  }
  const EntityType *catType = typeOrNull("minecraft:cat");
  if (catType == nullptr)
    return;
  if (!isSpawnPositionOk(world, spawnPos, *catType)) {
    ++stats.catPlacementRejected;
    return;
  }
  if (isCloseToVillage(world, spawnPos, 2)) {
    // CatSpawner.spawnInVillage：HOME 计数 > 4 且附近猫 < 5。
    if (world.pois().countInRange(PoiPos{spawnPos.x, spawnPos.y, spawnPos.z},
                                  48, poiTypeMask(PoiTypeId::Home),
                                  PoiOccupancy::IsOccupied) <= 4) {
      ++stats.catVillageRejected;
      return;
    }
    if (countCatsNear(world, spawnPos, 48.0, 8.0) >= 5) {
      ++stats.catVillageRejected;
      return;
    }
    spawnCat(world, spawnPos, false, stats);
    return;
  }
  // StructureTags.CATS_SPAWN_IN 中本仓库会真实生成的结构是 swamp_hut。
  if (structureWithPieceAt(world, spawnPos, "minecraft:swamp_hut").has_value()) {
    if (countCatsNear(world, spawnPos, 16.0, 8.0) > 0) {
      ++stats.catHutRejected;
      return;
    }
    spawnCat(world, spawnPos, true, stats);
    return;
  }
  ++stats.catNotVillageOrHut;
}

void CatSpawner::spawnCat(World &world, Pos pos, bool makePersistent,
                          CustomSpawnerStats &stats) {
  std::shared_ptr<Mob> cat = createMob(world, "minecraft:cat");
  if (!cat)
    return;
  cat->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Natural);
  if (makePersistent)
    cat->setPersistenceRequired();
  snapTo(*cat, static_cast<double>(pos.x) + 0.5, static_cast<double>(pos.y),
         static_cast<double>(pos.z) + 0.5, 0.0f);
  world.addEntity(cat);
  ++stats.catSpawned;
}

// ===========================================================================
// VillageSiege（显式未实现）
// ===========================================================================
void VillageSiege::tick(World &world, bool spawnEnemies,
                        CustomSpawnerStats &stats) {
  if (!spawnEnemies)
    return;
  ++stats.villageSiegeTicks;
  ++stats.villageSiegeUnimplemented;
  // 每进程只输出一次（多个维度/测试夹具不刷屏）。
  static bool logged = false;
  if (!logged) {
    logged = true;
    std::cerr << "redstone: S-5 VillageSiege is explicitly unimplemented "
                 "(no village DistanceTracker / ROLL_VILLAGE_SIEGE clock "
                 "marker); no siege zombies will be spawned\n";
  }
  (void)world;
  // 绝不在这里生成僵尸冒充围攻。
}

void CustomSpawnerSet::tick(World &world, bool spawnEnemies) {
  // 顺序对照 ServerLevel 构造时传入的 customSpawners 列表：
  // WanderingTrader -> Patrol -> Phantom -> Cat -> VillageSiege。
  wanderingTrader.tick(world, spawnEnemies, stats);
  patrol.tick(world, spawnEnemies, stats);
  phantom.tick(world, spawnEnemies, stats);
  cat.tick(world, spawnEnemies, stats);
  villageSiege.tick(world, spawnEnemies, stats);
}

} // namespace redstone::worldgen

// ===========================================================================
// World::tickCustomSpawners：对应 ServerLevel.tickCustomSpawners
// ===========================================================================
void redstone::World::tickCustomSpawners(bool spawnEnemies) {
  if (!customSpawnersEnabled || dimensionId_ != "minecraft:overworld")
    return;
  const auto start = std::chrono::steady_clock::now();
  worldgen::CustomSpawnerStats &stats = customSpawners_.stats;
  ++stats.ticks;
  // ServerChunkCache.tickChunks 只在 doMobSpawning 为真时调用 customSpawners。
  if (!spawnMobs) {
    ++stats.skippedSpawnMobsDisabled;
    stats.lastTickNs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start)
            .count());
    return;
  }
  customSpawners_.tick(*this, spawnEnemies);
  stats.lastTickNs = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - start)
          .count());
}
