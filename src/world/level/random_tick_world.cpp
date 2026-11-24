#include "world/level/internal.hpp"

#include "redstone/world/entity/living_entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/levelgen/climate.hpp"
#include "redstone/world/levelgen/feature.hpp"
#include "redstone/world/levelgen/noise_router.hpp"
#include "redstone/world/level/spawning/natural_spawner.hpp"
#include "redstone/world/level/spawning/spawn_placement.hpp"

#include <algorithm>
#include <cmath>
#include <set>

namespace redstone {
namespace {
int readNibbleLight(const std::optional<std::array<std::uint8_t, 2048>> &layer,
                    Pos pos) {
  if (!layer)
    return 0;
  const std::size_t idx = lightIndex(pos.x, pos.y, pos.z);
  const std::uint8_t byteVal = (*layer)[idx >> 1];
  return static_cast<int>((idx & 1u) ? (byteVal >> 4) : (byteVal & 0x0fu));
}

void dispatchRandomTickCell(World &world, RandomTickAccess &access, Pos pos,
                            const BlockState &state) {
  if (state.isRandomlyTicking().value_or(true)) {
    ++world.randomTickStats.blocksTicked;
    const RandomTickResult res = state.randomTick(access, pos, world.random);
    if (res == RandomTickResult::Applied)
      ++world.randomTickStats.ticksApplied;
    else {
      ++world.randomTickStats.ticksUnsupported;
      if (world.unsupportedRandomTickObserver)
        world.unsupportedRandomTickObserver(pos, state, false);
    }
  }
  const FluidState fluid = fluidStateOf(state);
  if (fluid.isRandomlyTicking()) {
    ++world.randomTickStats.fluidsTicked;
    const RandomTickResult res = fluid.randomTick(access, pos, world.random);
    if (res == RandomTickResult::Applied)
      ++world.randomTickStats.ticksApplied;
    else {
      ++world.randomTickStats.ticksUnsupported;
      if (world.unsupportedRandomTickObserver)
        world.unsupportedRandomTickObserver(pos, state, true);
    }
  }
}

[[noreturn]] [[gnu::cold]] void throwRandomTickError(const char *msg) {
  throw std::logic_error(msg);
}

inline void dispatchRandomTickIndex(World &world, RandomTickAccess &access,
                                    int sectionBlockX, int sectionBaseY,
                                    int sectionBlockZ, int blockIndex,
                                    BlockState::Id id) {
  const Pos targetPos{sectionBlockX + (blockIndex & 15),
                      sectionBaseY + ((blockIndex >> 8) & 15),
                      sectionBlockZ + ((blockIndex >> 4) & 15)};
  dispatchRandomTickCell(world, access, targetPos, BlockState::fromId(id));
}

class WorldRandomTickAccess final : public RandomTickAccess {
public:
  explicit WorldRandomTickAccess(World &world) : world_(world) {}

  BlockState getBlock(Pos pos) const override { return world_.getBlock(pos); }

  std::optional<bool> isFullFluid(Pos pos) const override {
    const auto state = world_.getBlockIfLoaded(pos);
    if (!state)
      return std::nullopt;
    return fluidStateOf(*state).isFull();
  }

  std::optional<bool> isWaterFluid(Pos pos) const override {
    const auto state = world_.getBlockIfLoaded(pos);
    if (!state)
      return std::nullopt;
    return fluidHasTag(fluidStateOf(*state).getType(), FluidTag::Water);
  }

  std::optional<int> lightBlockIntoUp(BlockState from,
                                      Pos above) const override {
    const auto to = world_.getBlockIfLoaded(above);
    if (!to)
      return std::nullopt;
    return lightBlockIntoUpFromStates(from, *to);
  }

  std::optional<int> maxLocalRawBrightness(Pos pos) const override {
    return world_.rawBrightness(pos);
  }

  std::optional<bool> isSnowySetting(Pos above) const override {
    const auto state = world_.getBlockIfLoaded(above);
    if (!state)
      return std::nullopt;
    return world_.hasBlockTag(*state, "minecraft:snow");
  }

  std::optional<bool> canSpreadGrassSurvive(BlockState state,
                                            Pos above) const override {
    const auto aboveState = world_.getBlockIfLoaded(above);
    if (!aboveState)
      return std::nullopt;
    return canStayAliveFromAboveState(state, *aboveState);
  }

  SpreadTargetResult canSpreadGrassTarget(BlockState spreadDefault,
                                          Pos targetAbove) const override {
    const auto aboveState = world_.getBlockIfLoaded(targetAbove);
    if (!aboveState)
      return SpreadTargetResult::Unsupported;
    const auto survives = canStayAliveFromAboveState(spreadDefault, *aboveState);
    if (!survives)
      return SpreadTargetResult::Unsupported;
    if (!*survives)
      return SpreadTargetResult::CannotSpread;
    if (fluidHasTag(fluidStateOf(*aboveState).getType(), FluidTag::Water))
      return SpreadTargetResult::CannotSpread;
    const auto snowy = world_.hasBlockTag(*aboveState, "minecraft:snow");
    if (!snowy)
      return SpreadTargetResult::Unsupported;
    return *snowy ? SpreadTargetResult::SpreadSnowy
                  : SpreadTargetResult::SpreadClear;
  }

  void setBlockAndUpdate(Pos pos, BlockState state) override {
    world_.setBlock(pos, state, 3, 512);
  }

  void setBlock(Pos pos, BlockState state, int flags) override {
    world_.setBlock(pos, state, flags, 512);
  }

  std::optional<bool> growSaplingTree(Pos pos, BlockState state,
                                      Random &random) override {
    return worldgen::growSaplingTreeInWorld(world_, pos, state, random);
  }

  std::optional<bool> canMushroomSurvive(Pos pos,
                                         BlockState) const override {
    const Pos belowPos = pos.relative(Direction::Down);
    const auto belowState = world_.getBlockIfLoaded(belowPos);
    if (!belowState)
      return std::nullopt;
    const auto overrides = world_.hasBlockTag(
        *belowState, "minecraft:overrides_mushroom_light_requirement");
    if (overrides && *overrides)
      return true;
    const auto brightness = world_.rawBrightness(pos);
    if (!brightness)
      return std::nullopt;
    return *brightness < 13 && isSolidRender(*belowState);
  }

  int minY() const override { return world_.minY(); }
  int maxBlockY() const override { return world_.maxY() - 1; }
  bool isLoaded(Pos pos) const override { return world_.isLoaded(pos); }
  bool hasChunkAt(Pos pos) const override { return inLoadedColumn(pos); }
  std::optional<int> blockBrightness(Pos pos) const override {
    return world_.blockBrightness(pos);
  }
  std::optional<bool> hasBlockTag(BlockState state,
                                  std::string_view tag) const override {
    return world_.hasBlockTag(state, tag);
  }
  bool isFaceSturdy(Pos pos, BlockState state, Direction dir) const override {
    return faceSturdy(world_, pos, state, dir);
  }
  bool isFaceFullBlockSupportOrCollision(Pos pos, BlockState state,
                                         Direction dir) const override {
    // Support and collision shapes are both checked via faceSturdy for full
    // face attachment; leaves are solid collision cubes in registered shapes.
    return faceSturdy(world_, pos, state, dir);
  }
  bool hasCollisionIntersecting(Pos pos, double x0, double y0, double z0,
                                double x1, double y1,
                                double z1) const override {
    const BlockState state = world_.getBlock(pos);
    const auto intersects = [&](const VoxelShape &boxes) {
      for (const ShapeBox &b : boxes) {
        if (b.x1 > x0 && b.x0 < x1 && b.y1 > y0 && b.y0 < y1 && b.z1 > z0 &&
            b.z0 < z1)
          return true;
      }
      return false;
    };
    return state.is(Blocks::MOVING_PISTON)
               ? intersects(collisionShape(world_, pos, state))
               : intersects(collisionShape(state));
  }
  void removeBlock(Pos pos, bool movedByPiston) override {
    world_.setBlock(pos, Blocks::AIR.defaultState(),
                    movedByPiston ? 67 : 3, 512);
  }
  void neighborChanged(Pos pos, const BlockRef &source) override {
    world_.neighborChanged(pos, source);
  }
  void scheduleTick(Pos pos, const BlockRef &block, int delay) override {
    world_.scheduleTick(pos, block, delay);
  }
  bool hasScheduledTick(Pos pos, const BlockRef &block) const override {
    return world_.hasScheduledTick(pos, block);
  }
  bool canSpreadFireAround(Pos pos) const override {
    return world_.anyPlayerCloseEnoughForFireSpread(pos);
  }
  bool spreadVinesEnabled() const override { return world_.spreadVines; }
  bool waterEvaporates() const override { return world_.waterEvaporates; }
  std::optional<bool> isRainingAt(Pos pos) const override {
    return world_.isRainingAt(pos);
  }

  std::optional<bool> trySpawnNetherPortalPiglin(Pos pos,
                                                 Random &random) override {
    if (world_.difficulty == Difficulty::Peaceful || !world_.spawnMobs ||
        !world_.spawnMonsters) {
      return false;
    }
    // 26.1 EnvironmentAttributes.NETHER_PORTAL_SPAWNS_PIGLINS: true in
    // OVERWORLD / OVERWORLD_CAVES, false by default in NETHER / END.
    if (!world_.dimension().netherPortalSpawnsPiglins)
      return false;
    if (random.nextInt(2000) >= static_cast<int>(world_.difficulty))
      return false;
    const int chunkX = pos.x >> 4;
    const int chunkZ = pos.z >> 4;
    const double centerX = static_cast<double>(chunkX * 16 + 8);
    const double centerZ = static_cast<double>(chunkZ * 16 + 8);
    const double limit = static_cast<double>(World::kSpawnDistanceBlock) *
                         static_cast<double>(World::kSpawnDistanceBlock);
    bool playerNearby = false;
    world_.playerGrid().forEachNonSpectatorPlayerInBoxXZ(
        centerX - World::kSpawnDistanceBlock,
        centerX + World::kSpawnDistanceBlock,
        centerZ - World::kSpawnDistanceBlock,
        centerZ + World::kSpawnDistanceBlock, [&](Entity &player) -> bool {
          const double dx = centerX - player.position.x;
          const double dz = centerZ - player.position.z;
          if (dx * dx + dz * dz < limit) {
            playerNearby = true;
            return false;
          }
          return true;
        });
    if (!playerNearby)
      return false;

    Pos floorPos = pos;
    while (floorPos.y > world_.minY() &&
           world_.getBlock(floorPos).is(Blocks::NETHER_PORTAL)) {
      floorPos = floorPos.relative(Direction::Down);
    }
    const EntityType *piglinType = entityType("minecraft:zombified_piglin");
    if (!piglinType)
      return false;
    if (!stateIsValidSpawn(world_.getBlock(floorPos), world_, floorPos,
                           *piglinType)) {
      return false;
    }
    std::shared_ptr<Mob> mob = createMob(world_, "minecraft:zombified_piglin");
    if (!mob)
      return false;
    const Pos spawnPos = floorPos.relative(Direction::Up);
    float yaw = std::fmod(random.nextFloat() * 360.0f, 360.0f);
    if (yaw >= 180.0f)
      yaw -= 360.0f;
    if (yaw < -180.0f)
      yaw += 360.0f;
    mob->setPos(static_cast<double>(spawnPos.x) + 0.5,
                static_cast<double>(spawnPos.y),
                static_cast<double>(spawnPos.z) + 0.5);
    mob->yaw = yaw;
    mob->oldYaw = yaw;
    mob->pitch = 0.0f;
    mob->oldPitch = 0.0f;
    mob->setYHeadRot(yaw);
    mob->finalizeSpawn(world_, EntitySpawnReason::Structure);
    mob->setPortalCooldown();
    if (auto vehicle = mob->getVehicle())
      vehicle->setPortalCooldown();
    world_.addEntity(mob);
    return true;
  }

  bool dropBlockResources(Pos pos, const BlockState &state,
                          Random &random) override {
    if (state.is(Blocks::SNOW)) {
      // Verified against 26.1 snow.json: pool requires entity_properties
      // ("this", {}), which fails when Block.getDrops runs with null
      // THIS_ENTITY during melt, yielding 0 drops.
      return true;
    }
    if (!state.block().isLeaves())
      return false;

    const Block &b = state.block();
    std::string_view saplingId;
    float saplingChance = 0.05f;
    bool hasApple = false;
    if (&b == &Blocks::OAK_LEAVES) {
      saplingId = "minecraft:oak_sapling";
      hasApple = true;
    } else if (&b == &Blocks::SPRUCE_LEAVES) {
      saplingId = "minecraft:spruce_sapling";
    } else if (&b == &Blocks::BIRCH_LEAVES) {
      saplingId = "minecraft:birch_sapling";
    } else if (&b == &Blocks::JUNGLE_LEAVES) {
      saplingId = "minecraft:jungle_sapling";
      saplingChance = 0.025f;
    } else if (&b == &Blocks::ACACIA_LEAVES) {
      saplingId = "minecraft:acacia_sapling";
    } else if (&b == &Blocks::CHERRY_LEAVES) {
      saplingId = "minecraft:cherry_sapling";
    } else if (&b == &Blocks::DARK_OAK_LEAVES) {
      saplingId = "minecraft:dark_oak_sapling";
      hasApple = true;
    } else if (&b == &Blocks::PALE_OAK_LEAVES) {
      saplingId = "minecraft:pale_oak_sapling";
    } else if (&b == &Blocks::MANGROVE_LEAVES) {
      // 26.1 mangrove_leaves.json drops only sticks (no propagule).
      saplingChance = 0.0f;
    } else if (&b == &Blocks::AZALEA_LEAVES) {
      saplingId = "minecraft:azalea";
    } else if (&b == &Blocks::FLOWERING_AZALEA_LEAVES) {
      saplingId = "minecraft:flowering_azalea";
    }

    if (!saplingId.empty() && random.nextFloat() < saplingChance)
      world_.spawnItem(pos, std::string(saplingId), 1);
    if (random.nextFloat() < 0.02f)
      world_.spawnItem(pos, "minecraft:stick", 1 + random.nextInt(2));
    if (hasApple && random.nextFloat() < 0.005f)
      world_.spawnItem(pos, "minecraft:apple", 1);
    return true;
  }

private:
  static std::optional<int> lightBlockIntoUpFromStates(BlockState from,
                                                       BlockState to) {
    const BlockLightProperties &fromProps = blockLightProperties(from);
    const BlockLightProperties &toProps = blockLightProperties(to);
    if (!fromProps.supported || !toProps.supported)
      return std::nullopt;
    if (lightFaceShapesOcclude(fromProps, toProps, LightDirection::Up))
      return 15;
    return static_cast<int>(toProps.dampening);
  }

  static std::optional<bool> canStayAliveFromAboveState(BlockState state,
                                                        BlockState aboveState) {
    if (aboveState.is(Blocks::SNOW)) {
      if (!aboveState.hasProperty("layers"))
        return std::nullopt;
      if (aboveState.getView("layers") == "1")
        return true;
    }
    if (fluidStateOf(aboveState).isFull())
      return false;
    const auto blocked = lightBlockIntoUpFromStates(state, aboveState);
    if (!blocked)
      return std::nullopt;
    return *blocked < 15;
  }

  bool inLoadedColumn(Pos pos) const {
    return world_.isChunkLoaded(pos.x >> 4, pos.z >> 4);
  }

  World &world_;
};
} // namespace

bool World::anyPlayerCloseEnoughForFireSpread(Pos pos) const {
  if (fireSpreadRadiusAroundPlayer == -1)
    return true;
  if (fireSpreadRadiusAroundPlayer <= 0)
    return false;
  const double radius = static_cast<double>(fireSpreadRadiusAroundPlayer);
  const double maxDistSq = radius * radius;
  const double tx = static_cast<double>(pos.x) + 0.5;
  const double ty = static_cast<double>(pos.y) + 0.5;
  const double tz = static_cast<double>(pos.z) + 0.5;
  for (const Vec3 &playerPos : fireSpreadPlayerPositions) {
    const double dx = playerPos.x - tx;
    const double dy = playerPos.y - ty;
    const double dz = playerPos.z - tz;
    if (dx * dx + dy * dy + dz * dz < maxDistSq)
      return true;
  }
  return playerGrid_.anyNonSpectatorPlayerWithin({tx, ty, tz}, radius);
}

template <class ChunkPtr>
static std::optional<int> readWorldBrightness(const LightService *lightService,
                                              ChunkPtr chunk, Pos pos, int cx,
                                              int cz, int minY, int maxY,
                                              bool blockOnly) {
  if (!chunk)
    return std::nullopt;
  if (lightService) {
    const auto blockView = lightService->latestLayerChunk(LightLayer::Block, cx, cz);
    if (blockView) {
      if (blockOnly) {
        if (pos.y >= maxY || pos.y < minY)
          return 0;
        return blockView->lightValue(LightLayer::Block, pos.x, pos.y, pos.z);
      }
      const auto skyView = lightService->latestLayerChunk(LightLayer::Sky, cx, cz);
      if (skyView) {
        if (pos.y >= maxY)
          return skyView->skyLightEnabled ? 15 : 0;
        if (pos.y < minY)
          return 0;
        const int block = blockView->lightValue(LightLayer::Block, pos.x, pos.y, pos.z);
        const int sky = skyView->lightValue(LightLayer::Sky, pos.x, pos.y, pos.z);
        return std::max(block, sky);
      }
    }
  }
  if (chunk->persistedLight && chunk->persistedLight->isLightOn) {
    if (pos.y >= maxY)
      return blockOnly ? 0 : 15;
    if (pos.y < minY)
      return 0;
    const int syRel = (pos.y >> 4) - (minY >> 4);
    if (syRel < 0 ||
        syRel >= static_cast<int>(chunk->persistedLightSectionIndex.size()))
      return 0;
    const int secIdx =
        chunk->persistedLightSectionIndex[static_cast<std::size_t>(syRel)];
    if (secIdx < 0)
      return 0;
    const PersistedLightSection &sec =
        chunk->persistedLight->sections[static_cast<std::size_t>(secIdx)];
    const int block = readNibbleLight(sec.blockLight, pos);
    if (blockOnly)
      return block;
    return std::max(block, readNibbleLight(sec.skyLight, pos));
  }
  return std::nullopt;
}

// 单层（天空光 / 方块光）亮度读取，对应 `Level.getBrightness(LightLayer, BlockPos)`。
// 与 `readWorldBrightness` 共用同一套数据来源与缺省语义，但绝不合成另一层：
// 没有对应层数据时返回 `std::nullopt`，绝不返回 `max(block, sky)` 冒充。
template <class ChunkPtr>
static std::optional<int>
readWorldLayerBrightness(const LightService *lightService, ChunkPtr chunk, Pos pos,
                         int cx, int cz, int minY, int maxY, LightLayer layer) {
  if (!chunk)
    return std::nullopt;
  if (lightService) {
    const auto view = lightService->latestLayerChunk(layer, cx, cz);
    if (view) {
      if (pos.y >= maxY)
        return layer == LightLayer::Sky && view->skyLightEnabled ? 15 : 0;
      if (pos.y < minY)
        return 0;
      return view->lightValue(layer, pos.x, pos.y, pos.z);
    }
  }
  if (chunk->persistedLight && chunk->persistedLight->isLightOn) {
    if (pos.y >= maxY)
      return layer == LightLayer::Sky ? 15 : 0;
    if (pos.y < minY)
      return 0;
    const int syRel = (pos.y >> 4) - (minY >> 4);
    if (syRel < 0 ||
        syRel >= static_cast<int>(chunk->persistedLightSectionIndex.size()))
      return 0;
    const int secIdx =
        chunk->persistedLightSectionIndex[static_cast<std::size_t>(syRel)];
    if (secIdx < 0)
      return 0;
    const PersistedLightSection &sec =
        chunk->persistedLight->sections[static_cast<std::size_t>(secIdx)];
    return layer == LightLayer::Sky ? readNibbleLight(sec.skyLight, pos)
                                    : readNibbleLight(sec.blockLight, pos);
  }
  return std::nullopt;
}

std::optional<int> World::rawBrightness(Pos pos) const {
  const int cx = chunkIndex(pos.x);
  const int cz = chunkIndex(pos.z);
  return readWorldBrightness(lightService_.get(), chunkAt(cx, cz), pos, cx, cz,
                             minY_, maxY_, false);
}

std::optional<int> World::blockBrightness(Pos pos) const {
  const int cx = chunkIndex(pos.x);
  const int cz = chunkIndex(pos.z);
  return readWorldBrightness(lightService_.get(), chunkAt(cx, cz), pos, cx, cz,
                             minY_, maxY_, true);
}

std::optional<int> World::skyBrightness(Pos pos) const {
  const int cx = chunkIndex(pos.x);
  const int cz = chunkIndex(pos.z);
  return readWorldLayerBrightness(lightService_.get(), chunkAt(cx, cz), pos, cx,
                                  cz, minY_, maxY_, LightLayer::Sky);
}

int World::maxLocalRawBrightness(Pos pos, int skyDarkening) const {
  // 对应 `LevelReader.getMaxLocalRawBrightness` 的世界边界短路：
  // 水平坐标越界（`>= 30000000` 或 `< -30000000`）时原版直接返回 15。
  if (pos.x < -30000000 || pos.z < -30000000 || pos.x >= 30000000 ||
      pos.z >= 30000000)
    return 15;
  const auto block = blockBrightness(pos);
  // 区块未加载 / 无光照数据：原版读到的方块光为 0，天空光也为 0。
  if (!block)
    return 0;
  const int darkening = std::max(0, skyDarkening);
  const auto sky = skyBrightness(pos);
  const int effectiveSky = sky ? std::max(0, *sky - darkening) : 0;
  return std::max(*block, effectiveSky);
}

namespace {
int spawnChunkCoordOf(double blockCoordinate) {
  return static_cast<int>(std::floor(blockCoordinate / 16.0));
}

// 对应 `ChunkMap.euclideanDistanceSquared`：区块中心取 `chunkX * 16 + 8`，
// 判定 `< 128 * 128 = 16384.0`（严格小于，127.9 纳入、128.1 排除）。
bool isWithinSpawnDistance(double playerX, double playerZ, int chunkX,
                           int chunkZ) {
  const double centerX = static_cast<double>(chunkX * 16 + 8);
  const double centerZ = static_cast<double>(chunkZ * 16 + 8);
  const double dx = centerX - playerX;
  const double dz = centerZ - playerZ;
  const double limit = static_cast<double>(World::kSpawnDistanceBlock) *
                       static_cast<double>(World::kSpawnDistanceBlock);
  return dx * dx + dz * dz < limit;
}
} // namespace

std::vector<Entity *> World::players() const {
  std::vector<Entity *> out;
  out.reserve(playerGrid_.size());
  playerGrid_.forEachPlayer([&](Entity &player) { out.push_back(&player); });
  return out;
}

std::vector<Entity *> World::nonSpectatorPlayers() const {
  std::vector<Entity *> out;
  out.reserve(playerGrid_.nonSpectatorCount());
  playerGrid_.forEachNonSpectatorPlayer(
      [&](Entity &player) { out.push_back(&player); });
  return out;
}

Entity *World::getNearestPlayer(Vec3 pos, double maxDistance) const {
  return playerGrid_.nearestNonSpectatorPlayer(pos, maxDistance);
}

Entity *World::getNearestPlayer(const Entity &source,
                                double maxDistance) const {
  // 源码对照 `EntityGetter.java:75-105`：距离基准是实体坐标（脚部），谓词为
  // `EntitySelector.NO_SPECTATORS`（不排除创造模式，与 `filterOutCreative=false` 一致）。
  return playerGrid_.nearestNonSpectatorPlayer(source.position, maxDistance);
}

bool World::containsAnyLiquid(const Aabb &box) const {
  // 源码对照 `LevelReader.containsAnyLiquid`：`floor(min)` 到 `ceil(max)`（左闭右开），
  // 按区段分组并在 `!sec.hasFluid()` 时整段跳过；不把「无区块数据」当作液体。
  const int x0 = static_cast<int>(std::floor(box.minX));
  const int x1 = static_cast<int>(std::ceil(box.maxX));
  const int y0 = std::max(static_cast<int>(std::floor(box.minY)), minY_);
  const int y1 = std::min(static_cast<int>(std::ceil(box.maxY)), maxY_);
  const int z0 = static_cast<int>(std::floor(box.minZ));
  const int z1 = static_cast<int>(std::ceil(box.maxZ));
  if (x0 >= x1 || y0 >= y1 || z0 >= z1)
    return false;
  const int cx0 = chunkIndex(x0);
  const int cx1 = chunkIndex(x1 - 1);
  const int cz0 = chunkIndex(z0);
  const int cz1 = chunkIndex(z1 - 1);
  const int sy0 = sectionIndex(y0);
  const int sy1 = sectionIndex(y1 - 1);
  for (int cx = cx0; cx <= cx1; ++cx) {
    const int bx0 = std::max(x0, cx << 4);
    const int bx1 = std::min(x1, (cx << 4) + 16);
    for (int cz = cz0; cz <= cz1; ++cz) {
      const Chunk *chunk = chunkAtCached(cx, cz);
      if (!chunk)
        continue;
      const int bz0 = std::max(z0, cz << 4);
      const int bz1 = std::min(z1, (cz << 4) + 16);
      for (int sy = sy0; sy <= sy1; ++sy) {
        const Section &sec = chunk->sections[static_cast<std::size_t>(sy)];
        if (!sec.hasFluid())
          continue;
        const int secYMin = minY_ + (sy << 4);
        const int by0 = std::max(y0, secYMin);
        const int by1 = std::min(y1, secYMin + 16);
        for (int x = bx0; x < bx1; ++x) {
          const int lx = x & 15;
          for (int y = by0; y < by1; ++y) {
            const int lyBase = ((y & 15) << 8) | lx;
            for (int z = bz0; z < bz1; ++z) {
              if (blockStateHasFluid(sec.get(lyBase | ((z & 15) << 4))))
                return true;
            }
          }
        }
      }
    }
  }
  return false;
}

int World::spawnableChunkCount() const {
  std::vector<std::uint64_t> keys;
  return spawnableChunkCountInto(keys);
}

int World::spawnableChunkCountInto(std::vector<std::uint64_t> &keys) const {
  // 对应 DistanceManager.naturalSpawnChunkCounter：该 ChunkTracker 的源节点是
  // 「化整到区块坐标后存在玩家（含旁观者）的区块」，等级按切比雪夫距离 +1 传播，
  // 只有等级 <= 8 的节点保留在 chunks 中，因此计数就是 17x17 方块并集大小。
  // 这里用可复用键列表 + 排序去重替代每刻构造 std::set（S-0 遗留 TODO）。
  keys.clear();
  std::size_t playerCount = 0;
  playerGrid_.forEachPlayer([&](Entity &player) {
    ++playerCount;
    const int playerChunkX = spawnChunkCoordOf(player.position.x);
    const int playerChunkZ = spawnChunkCoordOf(player.position.z);
    keys.reserve(keys.size() +
                 static_cast<std::size_t>((2 * kSpawnDistanceChunk + 1) *
                                          (2 * kSpawnDistanceChunk + 1)));
    for (int dx = -kSpawnDistanceChunk; dx <= kSpawnDistanceChunk; ++dx)
      for (int dz = -kSpawnDistanceChunk; dz <= kSpawnDistanceChunk; ++dz) {
        const int chunkX = playerChunkX + dx;
        const int chunkZ = playerChunkZ + dz;
        keys.push_back(
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunkX))
             << 32) |
            static_cast<std::uint32_t>(chunkZ));
      }
  });
  if (playerCount == 0)
    return 0;
  std::sort(keys.begin(), keys.end());
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  return static_cast<int>(keys.size());
}

std::vector<std::pair<int, int>> World::collectSpawningChunks() const {
  std::vector<std::pair<int, int>> out;
  collectSpawningChunksInto(out);
  return out;
}

namespace {
template <typename Visitor>
void visitSpawningChunks(const World &world, const PlayerSpatialGrid &playerGrid,
                         int kSpawnDistChunk, Visitor &&visit) {
  std::size_t playerCount = 0;
  playerGrid.forEachNonSpectatorPlayer([&](Entity &player) {
    ++playerCount;
    const double playerX = player.position.x;
    const double playerZ = player.position.z;
    const int playerChunkX = spawnChunkCoordOf(playerX);
    const int playerChunkZ = spawnChunkCoordOf(playerZ);
    for (int dx = -kSpawnDistChunk; dx <= kSpawnDistChunk; ++dx) {
      for (int dz = -kSpawnDistChunk; dz <= kSpawnDistChunk; ++dz) {
        const int chunkX = playerChunkX + dx;
        const int chunkZ = playerChunkZ + dz;
        const WorldChunk *chunk = world.chunkMap().findWorldChunk(chunkX, chunkZ);
        if (!chunk)
          continue;
        if (isWithinSpawnDistance(playerX, playerZ, chunkX, chunkZ))
          visit(chunkX, chunkZ, chunk);
      }
    }
  });
  (void)playerCount;
}
} // namespace

void World::collectSpawningChunksInto(
    std::vector<std::pair<int, int>> &out) const {
  // 对应 ChunkMap.collectSpawningChunks：候选区块集合来自 getSpawnCandidateChunks，
  // 先要求 holder 的 getTickingChunk() 非空，再过滤 anyPlayerCloseEnoughForSpawningInternal ——
  // 即存在 !isSpectator() 且 XZ 欧氏距离 < 128 的玩家。
  // 本层用 isChunkLoaded 表达“数据已驻留”，EntityTicking 门控由 S-4 的票据层
  // 在消费者侧施加（worldgen::canSpawnEntitiesInChunk 的 entityTickPositionReady）。
  out.clear();
  visitSpawningChunks(*this, playerGrid_, kSpawnDistanceChunk,
                      [&](int chunkX, int chunkZ, const WorldChunk *) {
                        out.emplace_back(chunkX, chunkZ);
                      });
  if (out.size() <= 1)
    return;
  // 原版此处不排序（随后用 level.random 洗牌）；排序只是为了去重并
  // 使单测的集合断言确定，洗牌后顺序仍由随机源决定。
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
}

void World::collectSpawningChunksInto(
    std::vector<worldgen::SpawningChunkCandidate> &out) const {
  out.clear();
  visitSpawningChunks(
      *this, playerGrid_, kSpawnDistanceChunk,
      [&](int chunkX, int chunkZ, const WorldChunk *chunk) {
        out.push_back(
            worldgen::SpawningChunkCandidate{chunkX, chunkZ, chunk});
      });
  if (out.size() <= 1)
    return;
  std::sort(out.begin(), out.end(),
            [](const worldgen::SpawningChunkCandidate &a,
               const worldgen::SpawningChunkCandidate &b) {
              return a.chunkX != b.chunkX ? a.chunkX < b.chunkX
                                          : a.chunkZ < b.chunkZ;
            });
  out.erase(std::unique(out.begin(), out.end(),
                        [](const worldgen::SpawningChunkCandidate &a,
                           const worldgen::SpawningChunkCandidate &b) {
                          return a.chunkX == b.chunkX && a.chunkZ == b.chunkZ;
                        }),
            out.end());
}

std::uint16_t World::sectionTickingBlockCountForTest(int chunkX, int sectionY,
                                                    int chunkZ) const {
  const Chunk *c = chunkAt(chunkX, chunkZ);
  if (!c)
    return 0;
  const int idx = sectionY - (minY_ >> 4);
  if (idx < 0 || idx >= sectionCount())
    return 0;
  return c->sections[static_cast<std::size_t>(idx)].tickingBlockCount;
}

std::uint16_t World::sectionFluidCountForTest(int chunkX, int sectionY,
                                              int chunkZ) const {
  const Chunk *c = chunkAt(chunkX, chunkZ);
  if (!c)
    return 0;
  const int idx = sectionY - (minY_ >> 4);
  if (idx < 0 || idx >= sectionCount())
    return 0;
  return c->sections[static_cast<std::size_t>(idx)].fluidCount;
}

std::uint8_t World::sectionStorageBitsForTest(int chunkX, int sectionY,
                                              int chunkZ) const {
  const Chunk *c = chunkAt(chunkX, chunkZ);
  if (!c)
    return 0;
  const int idx = sectionY - (minY_ >> 4);
  if (idx < 0 || idx >= sectionCount())
    return 0;
  return c->sections[static_cast<std::size_t>(idx)].bits();
}

std::array<std::uint8_t, World::kRandomTickMinisectionCount>
World::sectionRandomTickMinisectionsForTest(int chunkX, int sectionY,
                                            int chunkZ) const {
  std::array<std::uint8_t, kRandomTickMinisectionCount> out{};
  const Chunk *c = chunkAt(chunkX, chunkZ);
  if (!c)
    return out;
  const int idx = sectionY - (minY_ >> 4);
  if (idx < 0 || idx >= sectionCount())
    return out;
  return c->sections[static_cast<std::size_t>(idx)].randomTickByMinisection;
}

int World::nextRandomBlockIndex() {
  // Level.getBlockRandomPos LCG packed directly into YZX cell index [0..4095].
  randValue_ = randValue_ * 3u + 1013904223u;
  const std::uint32_t r = randValue_ >> 2;
  return static_cast<int>((r & 15u) | ((r >> 8) & 0xf00u) |
                          ((r >> 4) & 0xf0u));
}

[[gnu::noinline]] void World::tickSparseRandomTickHit(
    int chunkX, int sectionBaseY, int chunkZ, Section &section, int nth,
    RandomTickAccess &access) {
  int mini = 0;
  for (; mini < kRandomTickMinisectionCount; ++mini) {
    const int countInMini =
        section.randomTickByMinisection[static_cast<std::size_t>(mini)];
    if (nth >= countInMini)
      nth -= countInMini;
    else
      break;
  }
  if (mini >= kRandomTickMinisectionCount)
    throwRandomTickError(
        "random-tick minisection count mismatch during sparse lookup");
  const int sectionBlockX = chunkX * 16;
  const int sectionBlockZ = chunkZ * 16;
  const int start = mini * kRandomTickMinisectionSize;
  const SectionStorage *base = section.storage.get();
  if (!base) {
    if (!stateIsRandomlyTickingId(section.single))
      throwRandomTickError(
          "single-value section marked ticking without ticking state");
    const int blockIndex = start + nth;
    if (blockIndex >= kLightVolume)
      throwRandomTickError("random-tick single-value index out of bounds");
    dispatchRandomTickIndex(*this, access, sectionBlockX, sectionBaseY,
                            sectionBlockZ, blockIndex, section.single);
    return;
  }
  const int end = std::min(start + kRandomTickMinisectionSize, kLightVolume);
  const bool found = visitSectionStorage(base, [&](const auto *block) -> bool {
    for (int blockIndex = start; blockIndex < end; ++blockIndex) {
      const auto idx = block->indexAt(static_cast<std::size_t>(blockIndex));
      if (block->paletteTicking[idx] && nth-- == 0) {
        dispatchRandomTickIndex(*this, access, sectionBlockX, sectionBaseY,
                                sectionBlockZ, blockIndex, block->palette[idx]);
        return true;
      }
    }
    return false;
  });
  if (!found)
    throwRandomTickError(
        "failed to find nth randomly ticking block inside section");
}

[[gnu::noinline]] void World::tickDenseRandomTickSection(
    int chunkX, int sectionBaseY, int chunkZ, Section &section, int tickSpeed,
    RandomTickAccess &access) {
  ++randomTickStats.sectionsDensePath;
  randomTickStats.positionsProbed += static_cast<std::uint64_t>(tickSpeed);
  const int sectionBlockX = chunkX * 16;
  const int sectionBlockZ = chunkZ * 16;
  for (int p = 0; p < tickSpeed; ++p) {
    const int blockIndex = nextRandomBlockIndex();
    BlockState::Id id = 0;
    if (section.tryGetRandomlyTicking(blockIndex, id)) {
      dispatchRandomTickIndex(*this, access, sectionBlockX, sectionBaseY,
                              sectionBlockZ, blockIndex, id);
    }
  }
}

void World::tickRandomChunkSection(int chunkX, int sectionBaseY, int chunkZ,
                                   Section &section, int tickSpeed,
                                   RandomTickAccess &access) {
  std::uint16_t tickingCount = section.tickingBlockCount;
  if (tickingCount == 0)
    return;
  ++randomTickStats.sectionsVisited;

  // Lithium ServerLevelMixin: when ticking blocks <= 384, draw random index r;
  // only if r < tickingCount (N/4096 chance) scan from minisection offset.
  if (tickingCount <= kRandomTickSparseThreshold) {
    ++randomTickStats.sectionsSparsePath;
    randomTickStats.positionsProbed += static_cast<std::uint64_t>(tickSpeed);
    for (int p = 0; p < tickSpeed; ++p) {
      const int r = nextRandomBlockIndex();
      if (r < tickingCount) {
        tickSparseRandomTickHit(chunkX, sectionBaseY, chunkZ, section, r,
                                access);
        tickingCount = section.tickingBlockCount;
      }
    }
    return;
  }

  tickDenseRandomTickSection(chunkX, sectionBaseY, chunkZ, section, tickSpeed,
                             access);
}

namespace {
int sampleUniformInt(Random &random, int minInclusive, int maxInclusive) {
  return minInclusive + random.nextInt(maxInclusive - minInclusive + 1);
}

worldgen::BiomeClimateProperties fallbackBiomeClimate(std::string_view biomeId) {
  if (biomeId == "minecraft:desert" || biomeId == "minecraft:savanna" ||
      biomeId == "minecraft:savanna_plateau" ||
      biomeId == "minecraft:windswept_savanna" ||
      biomeId == "minecraft:badlands" ||
      biomeId == "minecraft:eroded_badlands" ||
      biomeId == "minecraft:wooded_badlands" ||
      biomeId == "minecraft:the_nether" ||
      biomeId == "minecraft:nether_wastes" ||
      biomeId == "minecraft:soul_sand_valley" ||
      biomeId == "minecraft:crimson_forest" ||
      biomeId == "minecraft:warped_forest" ||
      biomeId == "minecraft:basalt_deltas") {
    return worldgen::BiomeClimateProperties{
        false, 2.0f, worldgen::BiomeTemperatureModifier::None, 0.0f};
  }
  if (biomeId == "minecraft:the_end" || biomeId == "minecraft:end_highlands" ||
      biomeId == "minecraft:end_midlands" ||
      biomeId == "minecraft:small_end_islands" ||
      biomeId == "minecraft:end_barrens" || biomeId == "minecraft:the_void") {
    return worldgen::BiomeClimateProperties{
        false, 0.5f, worldgen::BiomeTemperatureModifier::None, 0.5f};
  }
  if (biomeId == "minecraft:frozen_ocean" ||
      biomeId == "minecraft:deep_frozen_ocean") {
    return worldgen::BiomeClimateProperties{
        true, 0.0f, worldgen::BiomeTemperatureModifier::Frozen, 0.5f};
  }
  if (biomeId == "minecraft:snowy_plains" || biomeId == "minecraft:ice_spikes" ||
      biomeId == "minecraft:frozen_river") {
    return worldgen::BiomeClimateProperties{
        true, 0.0f, worldgen::BiomeTemperatureModifier::None, 0.5f};
  }
  if (biomeId == "minecraft:snowy_taiga") {
    return worldgen::BiomeClimateProperties{
        true, -0.5f, worldgen::BiomeTemperatureModifier::None, 0.4f};
  }
  if (biomeId == "minecraft:snowy_beach") {
    return worldgen::BiomeClimateProperties{
        true, 0.05f, worldgen::BiomeTemperatureModifier::None, 0.3f};
  }
  if (biomeId == "minecraft:snowy_slopes") {
    return worldgen::BiomeClimateProperties{
        true, -0.3f, worldgen::BiomeTemperatureModifier::None, 0.9f};
  }
  if (biomeId == "minecraft:jagged_peaks" ||
      biomeId == "minecraft:frozen_peaks") {
    return worldgen::BiomeClimateProperties{
        true, -0.7f, worldgen::BiomeTemperatureModifier::None, 0.9f};
  }
  if (biomeId == "minecraft:grove") {
    return worldgen::BiomeClimateProperties{
        true, -0.2f, worldgen::BiomeTemperatureModifier::None, 0.8f};
  }
  if (biomeId == "minecraft:taiga") {
    return worldgen::BiomeClimateProperties{
        true, 0.25f, worldgen::BiomeTemperatureModifier::None, 0.8f};
  }
  if (biomeId == "minecraft:windswept_hills" ||
      biomeId == "minecraft:windswept_gravelly_hills" ||
      biomeId == "minecraft:windswept_forest" ||
      biomeId == "minecraft:stony_shore") {
    return worldgen::BiomeClimateProperties{
        true, 0.2f, worldgen::BiomeTemperatureModifier::None, 0.3f};
  }
  return worldgen::BiomeClimateProperties{
      true, 0.8f, worldgen::BiomeTemperatureModifier::None, 0.4f};
}

worldgen::BiomeClimateProperties
resolveBiomeClimate(const World &world, Pos pos) {
  const std::string_view biomeId = world.getBiome(pos);
  if (world.spawnRegistries != nullptr) {
    if (const auto *found = world.spawnRegistries->findBiomeClimate(biomeId))
      return *found;
  }
  return fallbackBiomeClimate(biomeId);
}

Precipitation precipitationForClimate(const worldgen::BiomeClimateProperties &c,
                                      Pos pos, int seaLevel) noexcept {
  if (!c.hasPrecipitation)
    return Precipitation::None;
  return c.coldEnoughToSnow(pos.x, pos.y, pos.z, seaLevel)
             ? Precipitation::Snow
             : Precipitation::Rain;
}
} // namespace

bool World::canHaveWeather() const noexcept {
  return dimension_.hasWeather && dimension_.hasSkyLight &&
         !dimension_.hasCeiling;
}

void World::setRainLevel(float value) noexcept {
  const float clamped = std::clamp(value, 0.0f, 1.0f);
  oRainLevel = clamped;
  rainLevel = clamped;
}

void World::setThunderLevel(float value) noexcept {
  const float clamped = std::clamp(value, 0.0f, 1.0f);
  oThunderLevel = clamped;
  thunderLevel = clamped;
}

void World::setWeatherParameters(int clearTime, int rainTimeVal,
                                 bool isRainingVal,
                                 bool isThunderingVal) noexcept {
  clearWeatherTime = clearTime;
  rainTime = rainTimeVal;
  thunderTime = rainTimeVal; // MinecraftServer.setWeatherParameters sets both.
  raining = isRainingVal;
  thundering = isThunderingVal;
}

void World::prepareWeather() noexcept {
  if (!canHaveWeather()) {
    oRainLevel = 0.0f;
    rainLevel = 0.0f;
    oThunderLevel = 0.0f;
    thunderLevel = 0.0f;
    return;
  }
  if (raining) {
    oRainLevel = 1.0f;
    rainLevel = 1.0f;
    if (thundering) {
      oThunderLevel = 1.0f;
      thunderLevel = 1.0f;
    } else {
      oThunderLevel = 0.0f;
      thunderLevel = 0.0f;
    }
  } else {
    oRainLevel = 0.0f;
    rainLevel = 0.0f;
    oThunderLevel = 0.0f;
    thunderLevel = 0.0f;
  }
}

void World::resetWeatherCycle() noexcept {
  rainTime = 0;
  raining = false;
  thunderTime = 0;
  thundering = false;
}

void World::advanceWeatherCycle() {
  const bool wasRaining = isRaining();
  if (canHaveWeather()) {
    if (advanceWeather) {
      int clearTime = clearWeatherTime;
      int tTime = thunderTime;
      int rTime = rainTime;
      bool isThunderingFlag = thundering;
      bool isRainingFlag = raining;
      if (clearTime > 0) {
        --clearTime;
        tTime = isThunderingFlag ? 0 : 1;
        rTime = isRainingFlag ? 0 : 1;
        isThunderingFlag = false;
        isRainingFlag = false;
      } else {
        if (tTime > 0) {
          if (--tTime == 0)
            isThunderingFlag = !isThunderingFlag;
        } else if (isThunderingFlag) {
          tTime = sampleUniformInt(random, 3600, 15600);
        } else {
          tTime = sampleUniformInt(random, 12000, 180000);
        }

        if (rTime > 0) {
          if (--rTime == 0)
            isRainingFlag = !isRainingFlag;
        } else if (isRainingFlag) {
          rTime = sampleUniformInt(random, 12000, 24000);
        } else {
          rTime = sampleUniformInt(random, 12000, 180000);
        }
      }
      thunderTime = tTime;
      rainTime = rTime;
      clearWeatherTime = clearTime;
      thundering = isThunderingFlag;
      raining = isRainingFlag;
    }

    oThunderLevel = thunderLevel;
    thunderLevel += thundering ? 0.01f : -0.01f;
    thunderLevel = std::clamp(thunderLevel, 0.0f, 1.0f);

    oRainLevel = rainLevel;
    rainLevel += raining ? 0.01f : -0.01f;
    rainLevel = std::clamp(rainLevel, 0.0f, 1.0f);
  }

  if (weatherEventObserver) {
    if (oRainLevel != rainLevel)
      weatherEventObserver(7, rainLevel, true); // RAIN_LEVEL_CHANGE
    if (oThunderLevel != thunderLevel)
      weatherEventObserver(8, thunderLevel, true); // THUNDER_LEVEL_CHANGE
    if (wasRaining != isRaining()) {
      // ClientboundGameEventPacket: START_RAINING = 1, STOP_RAINING = 2.
      weatherEventObserver(wasRaining ? 2 : 1, 0.0f, false);
      weatherEventObserver(7, rainLevel, false);
      weatherEventObserver(8, thunderLevel, false);
    }
  }
}

void World::updateSkyBrightness() noexcept {
  if (skyDarken != lastUpdatedSkyDarken_) {
    const int clamped = skyDarken < 0 ? 0 : (skyDarken > 15 ? 15 : skyDarken);
    baseSkyLightLevel_ = 15.0f - static_cast<float>(clamped);
  }
  float skyLight = baseSkyLightLevel_;
  if (canHaveWeather()) {
    const float thunder = getThunderLevel(1.0f);
    const float rain = getRainLevel(1.0f) - thunder;
    if (rain > 0.0f) {
      const float rainValue = skyLight + 0.3125f * (4.0f - skyLight);
      skyLight += rain * (rainValue - skyLight);
    }
    if (thunder > 0.0f) {
      const float thunderValue = skyLight + 0.52734375f * (4.0f - skyLight);
      skyLight += thunder * (thunderValue - skyLight);
    }
  }
  skyDarken = std::clamp(static_cast<int>(15.0f - skyLight), 0, 15);
  lastUpdatedSkyDarken_ = skyDarken;
}

int World::getHeight(HeightmapType type, int blockX, int blockZ) const {
  if (blockX >= -30000000 && blockZ >= -30000000 && blockX < 30000000 &&
      blockZ < 30000000) {
    if (isChunkLoaded(chunkIndex(blockX), chunkIndex(blockZ)))
      return height(type, blockX, blockZ) + 1;
    return minY_;
  }
  return seaLevel + 1;
}

bool World::canSeeSky(Pos pos) const {
  if (const auto sky = skyBrightness(pos))
    return *sky >= 15;
  return dimension_.hasSkyLight &&
         getHeight(HeightmapType::MotionBlocking, pos.x, pos.z) <= pos.y;
}

Precipitation World::precipitationAt(Pos pos) const {
  if (!isRaining())
    return Precipitation::None;
  if (!canSeeSky(pos))
    return Precipitation::None;
  if (getHeight(HeightmapType::MotionBlocking, pos.x, pos.z) > pos.y)
    return Precipitation::None;
  const worldgen::BiomeClimateProperties climate =
      resolveBiomeClimate(*this, pos);
  return precipitationForClimate(climate, pos, seaLevel);
}

void World::tickPrecipitation(Pos pos) {
  const int topY = getHeight(HeightmapType::MotionBlocking, pos.x, pos.z);
  const Pos topPos{pos.x, topY, pos.z};
  const Pos belowPos{pos.x, topY - 1, pos.z};
  if (!isChunkLoaded(chunkIndex(topPos.x), chunkIndex(topPos.z)))
    return;

  const worldgen::BiomeClimateProperties climate =
      resolveBiomeClimate(*this, topPos);

  // Biome.shouldFreeze(level, belowPos, true)
  if (!climate.warmEnoughToRain(belowPos.x, belowPos.y, belowPos.z, seaLevel) &&
      belowPos.y >= minY_ && belowPos.y < maxY_ &&
      blockBrightness(belowPos).value_or(0) < 10) {
    const BlockState belowState = getBlock(belowPos);
    const FluidState belowFluid = fluidStateOf(belowState);
    if (belowState.is(Blocks::WATER) && belowFluid.isSource()) {
      const auto isWaterAt = [this](Pos p) {
        return fluidHasTag(fluidStateOf(getBlock(p)).getType(),
                           FluidTag::Water);
      };
      const bool surroundedByWater =
          isWaterAt(belowPos.relative(Direction::West)) &&
          isWaterAt(belowPos.relative(Direction::East)) &&
          isWaterAt(belowPos.relative(Direction::North)) &&
          isWaterAt(belowPos.relative(Direction::South));
      if (!surroundedByWater)
        setBlock(belowPos, Blocks::ICE.defaultState(), 3);
    }
  }

  if (!isRaining())
    return;

  // Snow accumulation (ServerLevel.tickPrecipitation + Biome.shouldSnow)
  if (maxSnowAccumulationHeight > 0 &&
      precipitationForClimate(climate, topPos, seaLevel) ==
          Precipitation::Snow &&
      topPos.y >= minY_ && topPos.y < maxY_ &&
      blockBrightness(topPos).value_or(0) < 10) {
    const BlockState topState = getBlock(topPos);
    if (topState.isAir() || topState.is(Blocks::SNOW)) {
      const Pos snowSupportPos = topPos.relative(Direction::Down);
      bool canSurvive = false;
      if (snowSupportPos.y >= minY_) {
        const BlockState supportState = getBlock(snowSupportPos);
        if (!hasBlockTag(supportState, "minecraft:cannot_support_snow_layer")
                 .value_or(false)) {
          canSurvive =
              hasBlockTag(supportState, "minecraft:support_override_snow_layer")
                  .value_or(false) ||
              faceSturdy(*this, snowSupportPos, supportState, Direction::Up,
                         SupportType::Full) ||
              (supportState.is(Blocks::SNOW) &&
               supportState.getView("layers") == "8");
        }
      }
      if (canSurvive) {
        if (topState.is(Blocks::SNOW)) {
          int currentLayers = 1;
          const std::string_view lv = topState.getView("layers");
          if (lv.size() == 1 && lv[0] >= '1' && lv[0] <= '8')
            currentLayers = lv[0] - '0';
          const int limit = std::min(maxSnowAccumulationHeight, 8);
          if (currentLayers < limit) {
            const char digit[2] = {static_cast<char>('0' + currentLayers + 1),
                                   '\0'};
            setBlock(topPos, topState.with("layers", digit), 3);
          }
        } else {
          setBlock(topPos, Blocks::SNOW.defaultState(), 3);
        }
      }
    }
  }

  // Cauldron precipitation fill (ServerLevel.tickPrecipitation ->
  // CauldronBlock / LayeredCauldronBlock.handlePrecipitation)
  const worldgen::BiomeClimateProperties belowClimate =
      resolveBiomeClimate(*this, belowPos);
  const Precipitation belowPrecip =
      precipitationForClimate(belowClimate, belowPos, seaLevel);
  if (belowPrecip != Precipitation::None && belowPos.y >= minY_ &&
      belowPos.y < maxY_) {
    const BlockState belowState = getBlock(belowPos);
    belowState.block().handlePrecipitation(*this, belowPos, belowState,
                                           belowPrecip);
  }
}

void World::tickChunks() {
  // S-4：对应 ServerChunkCache.tickChunks 的 tickSpawningChunks，必须在
  // forEachBlockTickingChunk（随机刻）之前执行。因此它也在下面的
  // 提前返回之前：无随机刻区块（或 randomTickSpeed == 0）时仍然会刷怪。
  tickNaturalSpawning();
  if (canHaveWeather() &&
      (randomTickSpeed > 0 || (isRaining() && isThundering()))) {
    const std::uint64_t worldIndexRev = chunkMap_->worldIndexRevision();
    if (cachedWorldIndexRevision_ != worldIndexRev) {
      loadedChunksSorted_.clear();
      loadedChunksSorted_.reserve(chunkMap_->worldIndex().size());
      for (const auto &[key, chunk] : chunkMap_->worldIndex()) {
        if (!chunk || !chunk->loaded)
          continue;
        const int cx = static_cast<int>(key >> 32);
        const int cz = static_cast<int>(static_cast<std::uint32_t>(key));
        loadedChunksSorted_.push_back(TickingChunkEntry{key, chunk, cx, cz});
      }
      if (loadedChunksSorted_.size() > 1) {
        std::sort(loadedChunksSorted_.begin(), loadedChunksSorted_.end(),
                  [](const TickingChunkEntry &a, const TickingChunkEntry &b) {
                    return a.key < b.key;
                  });
      }
      cachedWorldIndexRevision_ = worldIndexRev;
    }
    const bool checkThunder = isRaining() && isThundering();
    for (const TickingChunkEntry &entry : loadedChunksSorted_) {
      if (!entry.chunk || !entry.chunk->loaded)
        continue;
      if (checkThunder &&
          (!entityTickPositionReady ||
           entityTickPositionReady(Pos{entry.x * 16, minY_, entry.z * 16}))) {
        if (random.nextInt(100000) == 0) {
          // TODO: LightningBolt entity & skeleton trap spawning.
        }
      }
      if (randomTickSpeed > 0 &&
          (!blockTickPositionReady ||
           blockTickPositionReady(Pos{entry.x * 16, minY_, entry.z * 16}))) {
        for (int i = 0; i < randomTickSpeed; ++i) {
          if (random.nextInt(48) == 0) {
            const int blockIdx = nextRandomBlockIndex();
            tickPrecipitation(Pos{entry.x * 16 + (blockIdx & 15),
                                  (blockIdx >> 8) & 15,
                                  entry.z * 16 + ((blockIdx >> 4) & 15)});
          }
        }
      }
    }
  }
  if (randomTickSpeed <= 0 || randomTickingChunks_.empty()) {
    // S-5：对应 ServerChunkCache.tickChunks 的 customSpawners 段。它不在
    // forEachBlockTickingChunk 的提前返回内，所以 randomTickSpeed == 0
    // 或没有可随机刻区块时仍必须执行（受 customSpawnersEnabled 与 spawnMobs 约束）。
    if (customSpawnersEnabled) {
      tickCustomSpawners(difficulty != Difficulty::Peaceful && spawnMobs &&
                         spawnMonsters);
    }
    return;
  }
  if (randomTickingDirty_) {
    std::sort(randomTickingChunks_.begin(), randomTickingChunks_.end(),
              [](const TickingChunkEntry &a, const TickingChunkEntry &b) {
                return a.key < b.key;
              });
    for (std::size_t i = 0; i < randomTickingChunks_.size(); ++i) {
      randomTickingChunks_[i].chunk->randomTickIndex =
          static_cast<std::uint32_t>(i);
    }
    randomTickingDirty_ = false;
  }
  randomTickChunkScratch_ = randomTickingChunks_;
  WorldRandomTickAccess access(*this);
  const int maxSections = sectionCount();
  for (const TickingChunkEntry &entry : randomTickChunkScratch_) {
    Chunk *chunk = entry.chunk;
    if (!chunk->loaded)
      continue;
    std::uint32_t mask = chunk->randomTickingSectionMask;
    if (mask == 0)
      continue;
    if (entityTickPositionReady &&
        !entityTickPositionReady(Pos{entry.x * 16, minY_, entry.z * 16}))
      continue;
    ++randomTickStats.chunksVisited;
    while (mask != 0) {
      const int si = std::countr_zero(mask);
      mask &= (mask - 1);
      if (si >= maxSections)
        break;
      Section &section = chunk->sections[static_cast<std::size_t>(si)];
      if (!section.isRandomlyTicking())
        continue;
      tickRandomChunkSection(entry.x, minY_ + si * 16, entry.z, section,
                             randomTickSpeed, access);
    }
  }
  // S-5：customSpawners 位于随机刻（forEachBlockTickingChunk）之后，受 customSpawnersEnabled 门控。
  if (customSpawnersEnabled) {
    tickCustomSpawners(difficulty != Difficulty::Peaceful && spawnMobs &&
                       spawnMonsters);
  }
}

void World::tick() {
  const auto worldTickStart = std::chrono::steady_clock::now();
  struct TickLightGuard {
    World &world;
    ~TickLightGuard() {
      world.inWorldTick_ = false;
      world.flushPendingLightCells();
    }
  };
  inWorldTick_ = true;
  TickLightGuard tickLightGuard{*this};
  advanceWeatherCycle();
  updateSkyBrightness();
  ++time_;
  if (dayTime_.has_value())
    ++(*dayTime_);
  handlingTick_ = true;
  // ServerLevel.tick: blockTicks.tick(gameTime, 65536, this::tickBlock).
  // LevelTicks collects the due ticks first, then runs them; ticks scheduled
  // during execution stay pending for the next tick.
  tickQueue_->tick(*this, time_, 65536,
                   [this](Pos pos, const Block *block) {
                     tickBlockAt(pos, block);
                   });
  // ServerLevel.tick: fluidTicks.tick(gameTime, 65536, this::tickFluid) runs
  // right after blockTicks and before ChunkSource.tick, with its own budget.
  fluidTickQueue_->tick(*this, time_, 65536,
                        [this](Pos pos, const Fluid *fluid) {
                          tickFluidAt(pos, fluid);
                        });
  // ServerLevel.tick -> ServerChunkCache.tick -> ServerChunkCache.tickChunks:
  // random block/fluid ticks run after scheduled ticks and before broadcasting
  // dirty block updates.
  const auto rtStart = std::chrono::steady_clock::now();
  playerGrid_.refreshAll();
  tickChunks();
  const auto rtEnd = std::chrono::steady_clock::now();
  randomTickStats.lastTickNs = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(rtEnd - rtStart)
          .count());
  // ServerChunkCache.tick broadcasts ChunkHolder's dirty block positions
  // after scheduled ticks and before block events. Event-induced piston
  // source changes stay pending until the following chunk broadcast phase.
  if (lightService_)
    lightService_->drainPublished();
  if (blockUpdatesBroadcastObserver)
    blockUpdatesBroadcastObserver();
  // ServerChunkCache.tick: ChunkMap.tick/ServerEntity.sendChanges follows
  // chunk broadcasts and precedes block events and this tick's entity motion.
  if (entityTrackingBroadcastObserver)
    entityTrackingBroadcastObserver();
  runEvents();
  handlingTick_ = false;
  // ServerLevel.tick: entities, then block entities.
  playerGrid_.refreshAll();
  tickEntities();
  if (traceUpdates)
    log.push_back({"block_entities", {}, ""});
  pistonTickBlockEntities(*this);
  tickContainerBlockEntities(*this);
  if (!genericBlockEntityTickers.empty() ||
      !pendingGenericBlockEntityTickers_.empty())
    tickGenericBlockEntities();
  if (blockEntityTicker)
    blockEntityTicker(*this);
  if (cleanup_.autoAdvance && cleanup_.manager) {
    const double elapsedMs =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - worldTickStart)
            .count();
    cleanup_.manager->advanceTick(elapsedMs);
  }
}

bool isSolidRenderState(const BlockState &state) {
  const BlockLightProperties &lp = lightPropertiesOf(state);
  return lp.supported && lp.canOcclude && lp.dampening == 15;
}

BlockState firePlacementState(World &world, Pos pos) {
  WorldRandomTickAccess access(world);
  return baseFireStateForPlacement(access, pos);
}

BlockState fireStateWithAge(World &world, Pos pos, int age) {
  BlockState placed = firePlacementState(world, pos);
  if (placed.is(Blocks::FIRE)) {
    const int clamped = std::clamp(age, 0, 15);
    return placed.with("age", std::to_string(clamped));
  }
  return placed;
}
} // namespace redstone
