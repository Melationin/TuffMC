#include "tuff/world/entity/mob/npc.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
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

#include "tuff/world/level/spawning/custom_spawners.hpp"

#include "tuff/world/level/world.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/level/spawning/mobs_at.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"

#include "tuff/generated/tags.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <numbers>
#include <random>
#include <string>
#include <vector>

namespace tuff::worldgen {
namespace {

const EntityType *typeOrNull(std::string_view id) {
  return entityType(std::string(id));
}

Pos blockPositionOf(const Entity &entity) {
  return Pos{static_cast<int>(std::floor(entity.position.x)),
             static_cast<int>(std::floor(entity.position.y)),
             static_cast<int>(std::floor(entity.position.z))};
}

std::vector<Entity *> alivePlayers(World &world) {
  std::vector<Entity *> players;
  players.reserve(world.playerGrid().size());
  world.playerGrid().forEachPlayer(
      [&](Entity &player) { players.push_back(&player); });
  return players;
}

bool isSpectator(const Entity &entity) {
  return entity.isSpectator();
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
  const int minChunkX = (centerX - radius) >> 4;
  const int maxChunkX = (centerX + radius) >> 4;
  const int minChunkZ = (centerZ - radius) >> 4;
  const int maxChunkZ = (centerZ + radius) >> 4;
  for (int x = minChunkX; x <= maxChunkX; ++x)
    for (int z = minChunkZ; z <= maxChunkZ; ++z)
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
  entity.setYHeadRot(yaw);
}

// 对应 ServerLevel.isBrightOutside()：!hasFixedTime && skyDarken < 4。
bool isBrightOutside(const World &world) {
  return !world.dimension().hasFixedTime && world.skyDarken < 4;
}

// 对应 PoiManager.sectionsToVillage（0..6 区段 BFS DistanceTracker）。
bool isCloseToVillage(World &world, Pos pos, int sectionDistance) {
  if (sectionDistance < 0 || sectionDistance > 6)
    return false;
  return world.pois().sectionsToVillage(pos.x >> 4, pos.y >> 4, pos.z >> 4) <=
         sectionDistance;
}

bool hasStructureWithPieceInTag(World &world, Pos pos, StructureTag tag) {
  const auto members =
      world.tagBundle().structures.members(static_cast<std::uint16_t>(tag));
  for (std::string_view structureId : members) {
    if (structureWithPieceAt(world, pos, structureId).has_value())
      return true;
  }
  return false;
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

bool findSpawnPositionNear(World &world, Random &random, const EntityType &type,
                           Pos reference, int radius, Pos &out) {
  const HeightmapType heightmap = spawnHeightmapType(type);
  for (int attempt = 0; attempt < 10; ++attempt) {
    const int x = reference.x + random.nextInt(radius * 2) - radius;
    const int z = reference.z + random.nextInt(radius * 2) - radius;
    const Pos candidate{x, world.height(heightmap, x, z) + 1, z};
    if (isSpawnPositionOk(world, candidate, type)) {
      out = candidate;
      return true;
    }
  }
  return false;
}

int countCatsNear(World &world, Pos center, double horizontal, double vertical) {
  const double x = center.x;
  const double y = center.y;
  const double z = center.z;
  const Aabb blockBox{x, y, z, x + 1, y + 1, z + 1};
  const Aabb box = blockBox.inflate(horizontal, vertical, horizontal);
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
WanderingTraderSpawner::WanderingTraderSpawner()
    : WanderingTraderSpawner(std::random_device{}()) {}

void WanderingTraderSpawner::tick(World &world, bool spawnEnemies,
                                  CustomSpawnerStats &stats) {
  (void)spawnEnemies; // 原版该 spawner 不读取 spawnEnemies
  if (!world.rules.spawnWanderingTraders)
    return;
  ++stats.traderTimerTicks;
  if (--tickDelay_ > 0)
    return;
  tickDelay_ = 1200;
  // SavedData accepts the full Java int range. Wrap before testing or clamping.
  spawnDelay_ =
      static_cast<std::int32_t>(static_cast<std::uint32_t>(spawnDelay_) - 1200u);
  dirty_ = true;
  if (spawnDelay_ > 0)
    return;
  spawnDelay_ = 24000;
  const int chanceToSpawn = spawnChance_;
  const auto nextChance =
      static_cast<std::int32_t>(static_cast<std::uint32_t>(chanceToSpawn) + 25u);
  spawnChance_ = std::clamp(nextChance, 25, 75);
  dirty_ = true;
  ++stats.traderDelayAttempts;
  if (random_.nextInt(100) <= chanceToSpawn) {
    if (spawn(world, stats)) {
      spawnChance_ = 25;
      dirty_ = true;
      ++stats.traderSuccesses;
    }
  }
}

nbt::Tag WanderingTraderSpawner::saveNbt() const {
  nbt::Tag data = nbt::Tag::makeCompound();
  data.put("spawn_delay", nbt::Tag::makeInt(spawnDelay_));
  data.put("spawn_chance", nbt::Tag::makeInt(spawnChance_));
  return data;
}

void WanderingTraderSpawner::loadNbt(const nbt::Tag &tag) {
  if (!tag.isCompound()) {
    spawnDelay_ = 24000;
    spawnChance_ = 25;
    dirty_ = false;
    return;
  }
  if (const nbt::Tag *delay = tag.get("spawn_delay");
      delay && delay->isInteger()) {
    spawnDelay_ = static_cast<int>(delay->asNumber());
  } else {
    spawnDelay_ = 24000;
  }
  if (const nbt::Tag *chance = tag.get("spawn_chance");
      chance && chance->isInteger()) {
    spawnChance_ = static_cast<int>(chance->asNumber());
  } else {
    spawnChance_ = 25;
  }
  dirty_ = false;
}

void WanderingTraderSpawner::loadFromDocument(const nbt::RootTag &root) {
  document_ = root;
  const nbt::Tag *data = root.value.get("data");
  if (data && data->isCompound())
    loadNbt(*data);
  else
    loadNbt(root.value);
}

void WanderingTraderSpawner::saveToDocument(nbt::RootTag &document) const {
  if (!document.value.isCompound())
    document.value = nbt::Tag::makeCompound();
  document.value.put("DataVersion",
                     nbt::Tag::makeInt(SavedData::kDefaultDataVersion));
  document.value.put("data", saveNbt());
}

bool WanderingTraderSpawner::loadFile(const std::filesystem::path &path) {
  if (auto root = saved_data::readGzipNbt(path)) {
    loadFromDocument(*root);
    return true;
  }
  return false;
}

bool WanderingTraderSpawner::saveIfDirty(const std::filesystem::path &path) {
  if (!dirty_)
    return false;
  nbt::RootTag doc = document_;
  doc.name.clear();
  saveToDocument(doc);
  saved_data::writeGzipNbtAtomic(path, doc, false);
  document_ = std::move(doc);
  dirty_ = false;
  return true;
}

bool WanderingTraderSpawner::spawn(World &world, CustomSpawnerStats &stats) {
  Entity *player = randomAlivePlayer(world);
  if (player == nullptr) {
    // 原版 getRandomPlayer() == null 时 spawn() 返回 true（视为成功），
    // 因此 spawnDelay 仍会回落、chance 会被重置；这里如实计数但不生成实体。
    ++stats.traderSkippedNoPlayer;
    return true;
  }
  if (random_.nextInt(10) != 0)
    return false;
  ++stats.traderSpawnAttempts;

  const EntityType *traderType = typeOrNull("minecraft:wandering_trader");
  if (traderType == nullptr) {
    // 类型注册表缺项属于构建错误，显式失败而不是静默。
    std::cerr << "tuff: custom spawner missing entity type for wandering "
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
  if (!findSpawnPositionNear(world, random_, *traderType, reference, 48,
                             spawnPos)) {
    ++stats.traderSkippedNoPosition;
    return false;
  }
  if (!hasEnoughSpace(world, spawnPos)) {
    ++stats.traderSkippedNoSpace;
    return false;
  }
  if (world.hasTag(world.getBiome(spawnPos),
                   BiomeTag::WithoutWanderingTraderSpawns)) {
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
  trader->setHomeTo(reference, 16);
  if (auto *wt = dynamic_cast<WanderingTrader *>(trader.get()))
    wt->setWanderTarget(reference);
  world.addEntity(trader);

  for (int i = 0; i < 2; ++i) {
    Pos llamaPos{};
    if (!findSpawnPositionNear(world, random_, *traderType,
                               blockPositionOf(*trader), 4, llamaPos)) {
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
    llama->setLeashed(true);
    llama->setLeashHolderUuid(trader->uuid);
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
  if (!spawnEnemies || !world.rules.spawnPatrols)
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
  // TODO: 完整数据包 EnvironmentAttributes (CAN_PILLAGER_PATROL_SPAWN) 尚未接入；
  // Timelines.EARLY_GAME enables patrols at Overworld clock tick 120000.
  if (!world.dimension().customSpawnersEnabled ||
      world.dimension().id == "minecraft:the_nether" ||
      world.dimension().id == "minecraft:the_end" ||
      (world.dimension().defaultClock == "minecraft:overworld" &&
       world.dayTime() < 120000) ||
      world.getBiome(spawnPos) == "minecraft:mushroom_fields") {
    ++stats.patrolBiomeRejected;
    return;
  }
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
  snapTo(*mob, static_cast<double>(pos.x), static_cast<double>(pos.y),
         static_cast<double>(pos.z), world.random.nextFloat() * 360.0f);
  if (leader) {
    if (auto *pm = dynamic_cast<PatrollingMonster *>(mob.get())) {
      pm->setPatrolLeader(true);
      pm->findPatrolTarget(world.random);
    }
  }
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
  if (!spawnEnemies || !world.rules.spawnPhantoms)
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
  const std::vector<Entity *> players = alivePlayers(world);
  for (Entity *playerPtr : players) {
    if (!playerPtr || playerPtr->isRemoved())
      continue;
    Entity &player = *playerPtr;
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
    const int y = playerPos.y + 20 + world.random.nextInt(15);
    const int x = playerPos.x - 10 + world.random.nextInt(21);
    const int z = playerPos.z - 10 + world.random.nextInt(21);
    const Pos spawnPos{x, y, z};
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
      groupData = phantom->finalizeSpawn(
          world.random, difficulty.getSpecialMultiplier(), groupData,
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
  // Java CatSpawner.java:38: StructureTags.CATS_SPAWN_IN (#minecraft:cats_spawn_in)。
  if (hasStructureWithPieceInTag(world, spawnPos, StructureTag::CatsSpawnIn)) {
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
  if (spawnEnemies) {
    ++stats.villageSiegeTicks;
    ++stats.villageSiegeUnimplemented;
  }

  if (spawnEnemies && !isBrightOutside(world)) {
    const std::int64_t dayTicks =
        ((world.dayTime() % 24000) + 24000) % 24000;
    if (!world.dimension().hasFixedTime && world.dimension().hasSkyLight &&
        dayTicks == 18000) {
      siegeState_ = (world.random.nextInt(10) == 0) ? State::SiegeTonight
                                                    : State::SiegeDone;
    }

    if (siegeState_ != State::SiegeDone) {
      if (!hasSetupSiege_) {
        if (!tryToSetupSiege(world, stats))
          return;
        hasSetupSiege_ = true;
      }

      if (nextSpawnTime_ > 0) {
        --nextSpawnTime_;
      } else {
        nextSpawnTime_ = 2;
        if (zombiesToSpawn_ > 0) {
          trySpawn(world, stats);
          --zombiesToSpawn_;
        } else {
          siegeState_ = State::SiegeDone;
        }
      }
    }
  } else {
    siegeState_ = State::SiegeDone;
    hasSetupSiege_ = false;
  }
}

bool VillageSiege::tryToSetupSiege(World &world, CustomSpawnerStats &stats) {
  for (Entity *ent : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(ent);
    if (!player || player->isRemoved() || player->isSpectator())
      continue;
    const Pos center = player->blockPosition();
    if (!world.isVillage(center))
      continue;
    if (world.hasTag(world.getBiome(center), BiomeTag::WithoutZombieSieges)) {
      ++stats.villageSiegeBiomeRejected;
      continue;
    }
    ++stats.villageSiegeAttempts;
    for (int i = 0; i < 10; ++i) {
      const float angle =
          world.random.nextFloat() * static_cast<float>(2.0 * std::numbers::pi);
      spawnX_ = center.x + static_cast<int>(std::floor(std::cos(angle) * 32.0f));
      spawnY_ = center.y;
      spawnZ_ = center.z + static_cast<int>(std::floor(std::sin(angle) * 32.0f));
      if (findRandomSpawnPos(world, Pos{spawnX_, spawnY_, spawnZ_}).has_value()) {
        nextSpawnTime_ = 0;
        zombiesToSpawn_ = 20;
        break;
      }
    }
    return true;
  }
  return false;
}

void VillageSiege::trySpawn(World &world, CustomSpawnerStats &stats) {
  const std::optional<Vec3> spawnPos =
      findRandomSpawnPos(world, Pos{spawnX_, spawnY_, spawnZ_});
  if (!spawnPos.has_value())
    return;
  std::shared_ptr<Mob> zombie = createMob(world, "minecraft:zombie");
  if (!zombie)
    return;
  snapTo(*zombie, spawnPos->x, spawnPos->y, spawnPos->z,
         world.random.nextFloat() * 360.0f);
  zombie->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Event);
  world.addEntity(zombie);
  ++stats.villageSiegeSpawned;
}

std::optional<Vec3> VillageSiege::findRandomSpawnPos(World &world, Pos pos) {
  const EntityType *zombieType = typeOrNull("minecraft:zombie");
  if (zombieType == nullptr)
    return std::nullopt;
  for (int i = 0; i < 10; ++i) {
    const int x = pos.x + world.random.nextInt(16) - 8;
    const int z = pos.z + world.random.nextInt(16) - 8;
    const int y = world.height(HeightmapType::WorldSurface, x, z) + 1;
    const Pos offset{x, y, z};
    if (world.isVillage(offset) &&
        SpawnPlacements::instance().checkSpawnRules(
            *zombieType, world, world.spawnRegistries, EntitySpawnReason::Event,
            offset, world.random)) {
      return Vec3{static_cast<double>(offset.x) + 0.5,
                  static_cast<double>(offset.y),
                  static_cast<double>(offset.z) + 0.5};
    }
  }
  return std::nullopt;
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

} // namespace tuff::worldgen

// ===========================================================================
// World::tickCustomSpawners：对应 ServerLevel.tickCustomSpawners
// ===========================================================================
void tuff::World::tickCustomSpawners(bool spawnEnemies) {
  if (!customSpawnersEnabled)
    return;
  const auto start = std::chrono::steady_clock::now();
  worldgen::CustomSpawnerStats &stats = customSpawners_->stats;
  ++stats.ticks;
  // ServerChunkCache.tickChunks 只在 doMobSpawning 为真时调用 customSpawners。
  if (!rules.spawnMobs) {
    ++stats.skippedSpawnMobsDisabled;
    stats.lastTickNs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start)
            .count());
    return;
  }
  customSpawners_->tick(*this, spawnEnemies);
  stats.lastTickNs = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - start)
          .count());
}
