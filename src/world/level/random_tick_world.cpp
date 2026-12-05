#include "world/level/internal.hpp"
#include "tuff/world/block/block_eyeblossom.hpp"

#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/levelgen/feature.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace tuff {
namespace {
void dispatchRandomTickCell(World &world, RandomTickAccess &access, Pos pos,
                            const BlockState &state) {
  auto &rtStats = world.diagnostics().randomTickStats;
  if (state.isRandomlyTicking().value_or(true)) {
    ++rtStats.blocksTicked;
    const RandomTickResult res = state.randomTick(access, pos, world.random);
    if (res == RandomTickResult::Applied)
      ++rtStats.ticksApplied;
    else {
      ++rtStats.ticksUnsupported;
      if (world.observers().unsupportedRandomTickObserver)
        world.observers().unsupportedRandomTickObserver(pos, state, false);
    }
  }
  const FluidState fluid = fluidStateOf(state);
  if (fluid.isRandomlyTicking()) {
    ++rtStats.fluidsTicked;
    const RandomTickResult res = fluid.randomTick(access, pos, world.random);
    if (res == RandomTickResult::Applied)
      ++rtStats.ticksApplied;
    else {
      ++rtStats.ticksUnsupported;
      if (world.observers().unsupportedRandomTickObserver)
        world.observers().unsupportedRandomTickObserver(pos, state, true);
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
  void gameEvent(GameEventId event, Pos pos,
                 const GameEventContext &ctx) override {
    world_.gameEvent(event, pos, ctx);
  }
  bool hasScheduledTick(Pos pos, const BlockRef &block) const override {
    return world_.hasScheduledTick(pos, block);
  }
  bool canSpreadFireAround(Pos pos) const override {
    return world_.anyPlayerCloseEnoughForFireSpread(pos);
  }
  bool spreadVinesEnabled() const override { return world_.rules.spreadVines; }
  bool waterEvaporates() const override { return world_.waterEvaporates; }
  std::optional<bool> isRainingAt(Pos pos) const override {
    return world_.isRainingAt(pos);
  }

  std::optional<bool> trySpawnNetherPortalPiglin(Pos pos,
                                                 Random &random) override {
    if (world_.difficulty == Difficulty::Peaceful || !world_.rules.spawnMobs ||
        !world_.rules.spawnMonsters) {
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

  std::optional<bool> eyeblossomOpen() const override {
    return eyeblossomOpenIn(world_);
  }

  float turtleEggHatchChance() const override {
    return turtleEggHatchChanceIn(world_);
  }

  void playSound(std::string_view soundId, SoundSource source, Pos pos,
                 float volume, float pitch) override {
    world_.playSound(soundId, source, pos, volume, pitch);
  }

  void levelEventBlockState(int type, Pos pos,
                            const BlockState &state) override {
    world_.levelEventBlockState(type, pos, state);
  }

  bool spawnHatchedTurtle(Pos pos, int eggIndex) override {
    std::shared_ptr<Mob> turtle = createMob(world_, "minecraft:turtle");
    if (!turtle)
      return false;
    turtle->setAge(Mob::kBabyStartAge);
    turtle->setHomeTo(pos, 16);
    turtle->setSpawnReason(EntitySpawnReason::Breeding);
    turtle->setPos(static_cast<double>(pos.x) + 0.3 +
                       static_cast<double>(eggIndex) * 0.2,
                   static_cast<double>(pos.y),
                   static_cast<double>(pos.z) + 0.3);
    turtle->oldPosition = turtle->position;
    turtle->yaw = 0.0f;
    turtle->oldYaw = 0.0f;
    turtle->pitch = 0.0f;
    turtle->oldPitch = 0.0f;
    turtle->setYHeadRot(0.0f);
    turtle->yHeadRotO = 0.0f;
    turtle->yBodyRot = 0.0f;
    turtle->yBodyRotO = 0.0f;
    world_.addEntity(std::move(turtle));
    return true;
  }

  bool dropBlockResources(Pos pos, const BlockState &state,
                          Random &random) override {
    (void)random;
    // Unified 26.1 loot table evaluation (World::randomSequences + block_drops
    // game rule): snow yields 0 when THIS_ENTITY is null; leaves drop
    // saplings/sticks/apples per vanilla blocks/*_leaves.json.
    world_.dropBlockLoot(pos, state);
    return true;
  }

  bool isContainerOpen(Pos pos) const override {
    if (const auto entity = world_.containerEntity(pos);
        entity && entity->openCount > 0) {
      return true;
    }
    const BlockState state = world_.getBlock(pos);
    if (isAnyChestBlock(state) && state.getView("type", "single") != "single") {
      const Pos partnerPos = chestConnectedBlockPos(pos, state);
      if (const auto partner = world_.containerEntity(partnerPos);
          partner && partner->openCount > 0) {
        return true;
      }
    }
    return false;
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
  if (rules.fireSpreadRadiusAroundPlayer == -1)
    return true;
  if (rules.fireSpreadRadiusAroundPlayer <= 0)
    return false;
  const double radius =
      static_cast<double>(rules.fireSpreadRadiusAroundPlayer);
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

void World::addRandomTickingChunk(Chunk &chunk, std::uint64_t key) {
  if (chunk.randomTickIndex != Chunk::kInvalidRandomTickIndex)
    return;
  chunk.randomTickIndex = static_cast<std::uint32_t>(randomTickingChunks_.size());
  const int chunkX = static_cast<int>(static_cast<std::int32_t>(key >> 32));
  const int chunkZ =
      static_cast<int>(static_cast<std::int32_t>(key & 0xffffffffu));
  randomTickingChunks_.push_back(TickingChunkEntry{key, &chunk, chunkX, chunkZ});
  randomTickingDirty_ = true;
}

void World::removeRandomTickingChunk(Chunk &chunk) {
  const std::uint32_t idx = chunk.randomTickIndex;
  if (idx == Chunk::kInvalidRandomTickIndex)
    return;
  const std::size_t lastIdx = randomTickingChunks_.size() - 1;
  if (idx != lastIdx) {
    TickingChunkEntry moved = randomTickingChunks_[lastIdx];
    randomTickingChunks_[idx] = moved;
    moved.chunk->randomTickIndex = idx;
    randomTickingDirty_ = true;
  }
  randomTickingChunks_.pop_back();
  chunk.randomTickIndex = Chunk::kInvalidRandomTickIndex;
}

void World::updateChunkRandomTickMask(Chunk &chunk, std::uint64_t key,
                                      int sectionIdx, bool sectionTicking) {
  if (sectionIdx < 0 || sectionIdx >= kSectionCapacity)
    return;
  const std::uint64_t bit = std::uint64_t{1} << sectionIdx;
  const std::uint64_t prevMask = chunk.randomTickingSectionMask;
  const std::uint64_t nextMask =
      sectionTicking ? (prevMask | bit) : (prevMask & ~bit);
  if (nextMask == prevMask)
    return;
  chunk.randomTickingSectionMask = nextMask;
  if (!chunk.loaded)
    return;
  if (prevMask == 0 && nextMask != 0)
    addRandomTickingChunk(chunk, key);
  else if (prevMask != 0 && nextMask == 0)
    removeRandomTickingChunk(chunk);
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
  const SectionStorage *base = section.storagePtr();
  if (!base) {
    const BlockState::Id sid = section.singleValue();
    if (!stateIsRandomlyTickingId(sid))
      throwRandomTickError(
          "single-value section marked ticking without ticking state");
    const int blockIndex = start + nth;
    if (blockIndex >= kLightVolume)
      throwRandomTickError("random-tick single-value index out of bounds");
    dispatchRandomTickIndex(*this, access, sectionBlockX, sectionBaseY,
                            sectionBlockZ, blockIndex, sid);
    return;
  }
  const int end = std::min(start + kRandomTickMinisectionSize, kLightVolume);
  const bool found = visitSectionStorage(base, [&](const auto *block) -> bool {
    using BlockT = std::remove_cv_t<std::remove_pointer_t<decltype(block)>>;
    for (int blockIndex = start; blockIndex < end; ++blockIndex) {
      if constexpr (BlockT::kIsDirect) {
        const BlockState::Id sid =
            block->valueAt(static_cast<std::size_t>(blockIndex));
        if (stateIsRandomlyTickingId(sid) && nth-- == 0) {
          dispatchRandomTickIndex(*this, access, sectionBlockX, sectionBaseY,
                                  sectionBlockZ, blockIndex, sid);
          return true;
        }
      } else {
        const auto idx = block->indexAt(static_cast<std::size_t>(blockIndex));
        if (block->extra.isTickingIndex(idx) && nth-- == 0) {
          dispatchRandomTickIndex(*this, access, sectionBlockX, sectionBaseY,
                                  sectionBlockZ, blockIndex,
                                  block->palette[idx]);
          return true;
        }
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
  auto &rtStats = diagnostics().randomTickStats;
  ++rtStats.sectionsDensePath;
  rtStats.positionsProbed += static_cast<std::uint64_t>(tickSpeed);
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
  auto &rtStats = diagnostics().randomTickStats;
  ++rtStats.sectionsVisited;

  // Lithium ServerLevelMixin: when ticking blocks <= 384, draw random index r;
  // only if r < tickingCount (N/4096 chance) scan from minisection offset.
  if (tickingCount <= kRandomTickSparseThreshold) {
    ++rtStats.sectionsSparsePath;
    rtStats.positionsProbed += static_cast<std::uint64_t>(tickSpeed);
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

void World::tickRandomTickingChunks() {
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
  auto &rtStats = diagnostics().randomTickStats;
  for (const TickingChunkEntry &entry : randomTickChunkScratch_) {
    Chunk *chunk = entry.chunk;
    if (!chunk->loaded)
      continue;
    std::uint64_t mask = chunk->randomTickingSectionMask;
    if (mask == 0)
      continue;
    if (observers_->blockTickPositionReady &&
        !observers_->blockTickPositionReady(
            Pos{entry.x * 16, minY_, entry.z * 16}))
      continue;
    ++rtStats.chunksVisited;
    while (mask != 0) {
      const int si = std::countr_zero(mask);
      mask &= (mask - 1);
      if (si >= maxSections)
        break;
      Section &section = chunk->sections[static_cast<std::size_t>(si)];
      if (!section.isRandomlyTicking())
        continue;
      tickRandomChunkSection(entry.x, minY_ + si * 16, entry.z, section,
                             rules.randomTickSpeed, access);
    }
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
} // namespace tuff
