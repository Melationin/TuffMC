#include "world/level/internal.hpp"
#include "tuff/world/block/block_eyeblossom.hpp"

#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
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

  World &world() noexcept { return world_; }
  const World &world() const noexcept { return world_; }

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

  std::optional<int> darkenedMaxLocalRawBrightness(Pos pos) const override {
    return world_.rawBrightness(pos, world_.skyDarken);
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
                                         Direction dirToNeighbour) const override {
    // Matches MultifaceBlock.canAttachTo (MultifaceBlock.java:259-264): full
    // support shape OR full collision shape on opposite(dirToNeighbour)
    // (leaves have empty support shape but full-cube collision shape).
    if (faceSturdy(world_, pos, state, opposite(dirToNeighbour),
                   SupportType::Full))
      return true;
    return state.block().isLeaves();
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
    // 对应 `Level.removeBlock(pos, movedByPiston)`（`Level.java:276-280`）：
    // 保留该位置原有流体（如含水树叶自然腐烂后遗留水源，见 `LeavesBlock.java:66-72`）。
    world_.removeBlock(pos, movedByPiston);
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

namespace detail {
World *tryWorldFromRandomTickAccess(RandomTickAccess &access) noexcept {
  if (auto *worldAccess = dynamic_cast<WorldRandomTickAccess *>(&access))
    return &worldAccess->world();
  return nullptr;
}

const World *tryWorldFromRandomTickAccess(
    const RandomTickAccess &access) noexcept {
  if (auto *worldAccess = dynamic_cast<const WorldRandomTickAccess *>(&access))
    return &worldAccess->world();
  return nullptr;
}

std::optional<int> darkenedMaxLocalRawBrightness(const RandomTickAccess &access,
                                                 Pos pos) {
  return access.darkenedMaxLocalRawBrightness(pos);
}
} // namespace detail

bool World::anyPlayerCloseEnoughForFireSpread(Pos pos) const {
  if (rules.fireSpreadRadiusAroundPlayer == -1)
    return true;
  if (rules.fireSpreadRadiusAroundPlayer <= 0)
    return false;
  const double radius =
      static_cast<double>(rules.fireSpreadRadiusAroundPlayer);
  const double maxDistSq = radius * radius;
  // Matches ServerLevel.canSpreadFireAround -> ChunkMap.anyPlayerCloseEnoughTo
  // (ChunkMap.java:962-972, Vec3.java:76-78): distance is measured to new Vec3(pos),
  // i.e., the integer block coordinates without a +0.5 center offset.
  const double tx = static_cast<double>(pos.x);
  const double ty = static_cast<double>(pos.y);
  const double tz = static_cast<double>(pos.z);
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
  const Section &sec = c->sections[static_cast<std::size_t>(idx)];
  if (sec.tickingBlockCount == 0)
    return out;
  for (int i = 0; i < kLightVolume; ++i) {
    if (stateIsRandomlyTickingId(sec.get(i))) {
      ++out[static_cast<std::size_t>(i) / kRandomTickMinisectionSize];
    }
  }
  return out;
}

int World::nextRandomBlockIndex() {
  // Level.getBlockRandomPos LCG packed directly into YZX cell index [0..4095].
  randValue_ = randValue_ * 3u + 1013904223u;
  const std::uint32_t r = randValue_ >> 2;
  return static_cast<int>((r & 15u) | ((r >> 8) & 0xf00u) |
                          ((r >> 4) & 0xf0u));
}

[[gnu::noinline]] void World::tickDenseRandomTickSection(
    int chunkX, int sectionBaseY, int chunkZ, Section &section, int tickSpeed,
    RandomTickAccess &access) {
  auto &rtStats = diagnostics().randomTickStats;
  ++rtStats.sectionsDensePath;
  rtStats.positionsProbed += static_cast<std::uint64_t>(tickSpeed);
  const int sectionBlockX = chunkX * 16;
  const int sectionBlockZ = chunkZ * 16;
  const SectionStorage *base = section.storagePtr();
  for (int p = 0; p < tickSpeed; ++p) {
    const int blockIndex = nextRandomBlockIndex();
    BlockState::Id id = 0;
    if (section.tryGetRandomlyTicking(base, blockIndex, id)) {
      dispatchRandomTickIndex(*this, access, sectionBlockX, sectionBaseY,
                              sectionBlockZ, blockIndex, id);
      base = section.storagePtr();
    }
  }
}

void World::tickRandomChunkSection(int chunkX, int sectionBaseY, int chunkZ,
                                   Section &section, int tickSpeed,
                                   RandomTickAccess &access) {
  const std::uint16_t tickingCount = section.tickingBlockCount;
  if (tickingCount == 0)
    return;
  auto &rtStats = diagnostics().randomTickStats;
  ++rtStats.sectionsVisited;

  // Match ServerLevel.tickChunk: test the exact coordinate drawn from
  // Level.getBlockRandomPos instead of remapping random values to ordinals,
  // while using the inline exact-cell list (<= 8) or 128-bit (32 cells/bit)
  // occupancy bitmask as an O(1) fast filter on sparse sections.
  if (tickingCount <= kRandomTickSparseThreshold) {
    ++rtStats.sectionsSparsePath;
    rtStats.positionsProbed += static_cast<std::uint64_t>(tickSpeed);
    if (!section.isRandomTickFilterValid()) [[unlikely]]
      section.rebuildRandomTickFilter();
    const int sectionBlockX = chunkX * 16;
    const int sectionBlockZ = chunkZ * 16;
    if (tickingCount <= kRandomTickExactLimit) {
      std::uint16_t curCount = tickingCount;
      for (int p = 0; p < tickSpeed; ++p) {
        const int blockIndex = nextRandomBlockIndex();
        const auto target = static_cast<std::uint16_t>(blockIndex);
        bool hit = false;
        for (std::uint16_t i = 0; i < curCount; ++i) {
          if (section.randomTickFilter.exactCells[i] == target) {
            hit = true;
            break;
          }
        }
        if (!hit)
          continue;
        const BlockState::Id id = section.get(blockIndex);
        dispatchRandomTickIndex(*this, access, sectionBlockX, sectionBaseY,
                                sectionBlockZ, blockIndex, id);
        curCount = section.tickingBlockCount;
        if (curCount == 0) [[unlikely]] {
          for (++p; p < tickSpeed; ++p)
            (void)nextRandomBlockIndex();
          return;
        }
        if (curCount > kRandomTickExactLimit ||
            !section.isRandomTickFilterValid()) [[unlikely]] {
          const SectionStorage *base = section.storagePtr();
          for (++p; p < tickSpeed; ++p) {
            const int remIdx = nextRandomBlockIndex();
            BlockState::Id remId = 0;
            if (section.tryGetRandomlyTicking(base, remIdx, remId)) {
              dispatchRandomTickIndex(*this, access, sectionBlockX,
                                      sectionBaseY, sectionBlockZ, remIdx,
                                      remId);
              base = section.storagePtr();
            }
          }
          return;
        }
      }
      return;
    }

    const SectionStorage *base = section.storagePtr();
    std::uint64_t occ0 = section.randomTickFilter.occupancyBits[0];
    std::uint64_t occ1 = section.randomTickFilter.occupancyBits[1];
    for (int p = 0; p < tickSpeed; ++p) {
      const int blockIndex = nextRandomBlockIndex();
      const unsigned bucket = static_cast<unsigned>(blockIndex) >> 5u;
      const std::uint64_t word = (bucket < 64u) ? occ0 : occ1;
      if (((word >> (bucket & 63u)) & 1ull) == 0ull)
        continue;
      BlockState::Id id = 0;
      if (section.tryGetRandomlyTicking(base, blockIndex, id)) {
        dispatchRandomTickIndex(*this, access, sectionBlockX, sectionBaseY,
                                sectionBlockZ, blockIndex, id);
        base = section.storagePtr();
        if (section.tickingBlockCount <= kRandomTickExactLimit ||
            !section.isRandomTickFilterValid()) [[unlikely]] {
          for (++p; p < tickSpeed; ++p) {
            const int remIdx = nextRandomBlockIndex();
            BlockState::Id remId = 0;
            if (section.tryGetRandomlyTicking(base, remIdx, remId)) {
              dispatchRandomTickIndex(*this, access, sectionBlockX,
                                      sectionBaseY, sectionBlockZ, remIdx,
                                      remId);
              base = section.storagePtr();
            }
          }
          return;
        }
        occ0 = section.randomTickFilter.occupancyBits[0];
        occ1 = section.randomTickFilter.occupancyBits[1];
      }
    }
    return;
  }

  tickDenseRandomTickSection(chunkX, sectionBaseY, chunkZ, section, tickSpeed,
                             access);
}

void World::tickRandomTickingChunks() {
  randomTickChunkScratch_ = loadedChunksSorted_;
  WorldRandomTickAccess access(*this);
  const int maxSections = sectionCount();
  auto &rtStats = diagnostics().randomTickStats;
  const std::size_t chunkCount = randomTickChunkScratch_.size();
  for (std::size_t idx = 0; idx < chunkCount; ++idx) {
#if defined(__GNUC__) || defined(__clang__)
    if (idx + 2 < chunkCount) {
      if (const Chunk *nextChunk = randomTickChunkScratch_[idx + 2].chunk)
        __builtin_prefetch(nextChunk, 0, 1);
    }
#endif
    const TickingChunkEntry &entry = randomTickChunkScratch_[idx];
    Chunk *chunk = entry.chunk;
    if (!chunk || !chunk->loaded)
      continue;
    const Pos chunkOrigin{entry.x * 16, minY_, entry.z * 16};
    // 对应 `ChunkMap.forEachBlockTickingChunk`（`ChunkMap.java:945-955`）、
    // `ChunkMap.prepareTickingChunk`（`ChunkMap.java:674-688`）与
    // `DistanceManager.forEachEntityTickingChunk`（`DistanceManager.java:177-185`）：
    // 托管模式下优先使用 `randomTickPositionReady`（仅要求模拟等级 <= 31 且
    // ticking chunk 1 格邻居环就绪，不要求 2 格环或实体数据）；
    // 离线单测仅安装 blockTickPositionReady / entityTickPositionReady 时沿用回退组合；
    // 无观测器安装时保持已加载区块回退。
    if (observers_->randomTickPositionReady) {
      if (!observers_->randomTickPositionReady(chunkOrigin))
        continue;
    } else {
      if (observers_->blockTickPositionReady &&
          !observers_->blockTickPositionReady(chunkOrigin))
        continue;
      if (observers_->entityTickPositionReady &&
          !observers_->entityTickPositionReady(chunkOrigin))
        continue;
    }
    // ServerLevel.tickChunk: iceandsnow runs per block-ticking chunk right
    // before that chunk's random block/fluid ticks.
    for (int i = 0; i < rules.randomTickSpeed; ++i) {
      if (random.nextInt(48) != 0)
        continue;
      const int blockIdx = nextRandomBlockIndex();
      tickPrecipitation(Pos{entry.x * 16 + (blockIdx & 15),
                            (blockIdx >> 8) & 15,
                            entry.z * 16 + ((blockIdx >> 4) & 15)});
    }
    if (!chunk->loaded)
      continue;
    std::uint64_t mask = chunk->randomTickingSectionMask;
    if (mask == 0)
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
