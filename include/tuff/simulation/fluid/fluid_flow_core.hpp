#pragma once
#ifdef TUFF_CARPET
#include "mods/carpet/gameplay.hpp"
#endif
// 独立流体流动与含水方块交互模板核心（零 World / Entity / LevelEvent / tuff_core 依赖）：
// 精确复刻 MC Java 26.1 `FlowingFluid` / `WaterFluid` / `LavaFluid` / `LiquidBlock`
// 与 `SimpleWaterloggedBlock` 的流动、寻坡、凝结与含水逻辑，供 `World` 与
// `FixedGridWorld` 共用同一份代码。
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace tuff::fluid_sim {

inline constexpr int kLevelEventLavaFizz = 1501;

#ifdef TUFF_CARPET
template <class W>
inline bool formsDeepslate(const W &world, Pos pos) {
  if constexpr (requires { world.dimensionId(); })
    return carpet::renewableDeepslate && pos.y < 0 &&
           world.dimensionId() == "minecraft:overworld";
  return false;
}
#endif

template <class W> struct FluidWorldTraits {
  static bool fastLava(const W &w) noexcept {
    if constexpr (requires { w.fastLava(); }) {
      return w.fastLava();
    } else {
      return false;
    }
  }

  static bool waterSourceConversion(const W &w) noexcept {
    if constexpr (requires { w.rules.waterSourceConversion; }) {
      return w.rules.waterSourceConversion;
    } else {
      return true;
    }
  }

  static bool lavaSourceConversion(const W &w) noexcept {
    if constexpr (requires { w.rules.lavaSourceConversion; }) {
      return w.rules.lavaSourceConversion;
    } else {
      return false;
    }
  }

  // A sparse simulator may omit observers entirely. Hosts that provide
  // callbacks receive the same effects without specializing the whole trait.
  static void dropBlockLoot(W &w, Pos p, const BlockState &state) {
    if constexpr (requires { w.dropBlockLoot(p, state); })
      w.dropBlockLoot(p, state);
  }

  static void levelEvent(W &w, int event, Pos p, int data) {
    if constexpr (requires { w.levelEvent(event, p, data); })
      w.levelEvent(event, p, data);
  }

  static void playSound(W &w, std::string_view id, Pos p, float volume,
                        float pitch) {
    if constexpr (requires { w.playSound(id, p, volume, pitch); })
      w.playSound(id, p, volume, pitch);
  }

  static bool faceSturdy(W &w, Pos pos, const BlockState &state, Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdyT(w, pos, state, dir, type);
  }

  static VoxelShape collisionShape(W &w, Pos pos, const BlockState &state) {
    return tuff::collisionShapeT(w, pos, state);
  }

  static bool hasTag(const W &w, const BlockState &state,
                     BlockTag tag) noexcept {
    return w.hasTag(state, tag);
  }
};

// ---------------------------------------------------------------------------
// 纯静态几何与流体/容器谓词（实现位于 src/simulation/fluid_flow_core.cpp）
// ---------------------------------------------------------------------------
bool fluidShapesSealSharedFace(const VoxelShape &source,
                               const VoxelShape &target, Direction direction);
bool isWaterloggedHost(const BlockState &state);
bool canPlaceLiquid(const BlockState &state, const Fluid &type);

namespace detail {

struct FluidPair {
  const Fluid *source = nullptr;
  const Fluid *flowing = nullptr;
};

inline FluidPair familyOf(const Fluid &fluid) {
  if (fluid.isSame(Fluids::water()))
    return {&Fluids::water(), &Fluids::flowingWater()};
  if (fluid.isSame(Fluids::lava()))
    return {&Fluids::lava(), &Fluids::flowingLava()};
  return {&fluid, &fluid};
}

bool canHoldAnyFluid(const BlockState &state);
bool isNonFillableLiquidContainer(const BlockState &state);
bool mergedFaceOccludes(const VoxelShape &source, const VoxelShape &target,
                        Direction direction);
bool isFullCube(const VoxelShape &shape);

struct SharedFaceCacheEntry {
  BlockState::Id source = 0;
  BlockState::Id target = 0;
  Direction direction = Direction::Down;
  bool pass = false;
  bool valid = false;
};

inline constexpr std::size_t kSharedFaceCacheSize = 256;
std::array<SharedFaceCacheEntry, kSharedFaceCacheSize> &sharedFaceCache();
std::size_t sharedFaceSlot(BlockState::Id source, BlockState::Id target,
                           Direction direction);

template <class W>
inline int dropOff(const W &world, const Fluid &fluid) {
  if (FluidWorldTraits<W>::fastLava(world) && fluid.isSame(Fluids::lava()))
    return 1;
  return fluid.dropOff();
}

template <class W>
inline int slopeFindDistance(const W &world, const Fluid &fluid) {
  if (FluidWorldTraits<W>::fastLava(world) && fluid.isSame(Fluids::lava()))
    return 4;
  return fluid.slopeFindDistance();
}

template <class W>
inline int tickDelay(const W &world, const Fluid &fluid) {
  if (FluidWorldTraits<W>::fastLava(world) && fluid.isSame(Fluids::lava()))
    return 10;
  return fluid.tickDelay();
}

template <class W>
inline bool canHoldSpecificFluid(W &, Pos, const BlockState &state,
                                 const Fluid &newFluid) {
  if (!state.block().isLiquidContainer())
    return true;
  return tuff::fluid_sim::canPlaceLiquid(state, newFluid);
}

template <class W>
inline bool canHoldFluid(W &world, Pos pos, const BlockState &state,
                         const Fluid &newFluid) {
  return canHoldAnyFluid(state) &&
         canHoldSpecificFluid(world, pos, state, newFluid);
}

inline bool isSourceBlockOfThisType(const FluidState &state,
                                    const Fluid &self) {
  return state.getType().isSame(self) && state.isSource();
}

inline FluidState getFlowing(const Fluid &self, int amount, bool falling) {
  return FluidState(*familyOf(self).flowing, static_cast<std::uint8_t>(amount),
                    falling);
}

inline FluidState getSource(const Fluid &self, bool falling) {
  return FluidState(*familyOf(self).source, 8, falling);
}

template <class W>
inline bool fluidCanConvertToSource(W &world, const Fluid &self) {
  return self.canConvertToSource(
      FluidWorldTraits<W>::waterSourceConversion(world),
      FluidWorldTraits<W>::lavaSourceConversion(world));
}

inline constexpr int kMaxSlopeFindDistance = 4;
inline constexpr int kSpreadCacheRadius = kMaxSlopeFindDistance + 1;
inline constexpr int kSpreadCacheWidth = kSpreadCacheRadius * 2 + 1;
inline constexpr std::size_t kSpreadCacheCells =
    static_cast<std::size_t>(kSpreadCacheWidth * kSpreadCacheWidth);

class SpreadResult {
public:
  void clear() { size_ = 0; }
  void append(Direction direction, const FluidState &fluid) {
    if (size_ == directions_.size())
      return;
    directions_[size_] = direction;
    fluids_[size_] = fluid;
    ++size_;
  }
  std::size_t size() const { return size_; }
  Direction direction(std::size_t i) const { return directions_[i]; }
  const FluidState &fluid(std::size_t i) const { return fluids_[i]; }

private:
  std::array<Direction, 4> directions_{};
  std::array<FluidState, 4> fluids_{};
  std::size_t size_ = 0;
};

} // namespace detail

// ---------------------------------------------------------------------------
// 前向声明
// ---------------------------------------------------------------------------
template <class W>
inline bool fluidCanPassThroughWallT(W &world, Direction direction,
                                     Pos sourcePos,
                                     const BlockState &sourceState,
                                     Pos targetPos,
                                     const BlockState &targetState);

template <class W>
inline float fluidHeightT(W &world, Pos pos, const FluidState &state);

template <class W>
inline FluidState fluidNewLiquidT(W &world, Pos pos,
                                  const BlockState &blockState,
                                  const Fluid &self);

template <class W>
inline bool placeLiquidT(W &world, Pos pos, const BlockState &state,
                         const FluidState &fluidState);

namespace detail {

template <class W>
inline bool canBeReplacedWith(const FluidState &state, W &world, Pos pos,
                              const Fluid &other, Direction direction) {
  const Fluid &self = state.getType();
  if (self.isEmpty())
    return true;
  if (self.isSame(Fluids::water()))
    return direction == Direction::Down &&
           !fluidHasTag(other, FluidTag::Water);
  if (self.isSame(Fluids::lava()))
    return fluidHeightT(world, pos, state) >= 0.44444445f &&
           fluidHasTag(other, FluidTag::Water);
  return false;
}

template <class W>
inline int computeSpreadDelay(W &world, Pos pos, const Fluid &self,
                              const FluidState &oldState,
                              const FluidState &newState) {
  int result = tickDelay(world, self);
  if (!self.isSame(Fluids::lava()))
    return result;
  if (oldState.isEmpty() || newState.isEmpty())
    return result;
  if (oldState.isFalling() || newState.isFalling())
    return result;
  if (fluidHeightT(world, pos, newState) <= fluidHeightT(world, pos, oldState))
    return result;
  if (world.random.nextInt(4) != 0)
    result *= 4;
  return result;
}

template <class W>
inline bool canMaybePassThrough(W &world, const Fluid &self, Pos sourcePos,
                                const BlockState &sourceState,
                                Direction direction, Pos testPos,
                                const BlockState &testState,
                                const FluidState &testFluidState) {
  return !isSourceBlockOfThisType(testFluidState, self) &&
         canHoldAnyFluid(testState) &&
         fluidCanPassThroughWallT(world, direction, sourcePos, sourceState,
                                  testPos, testState);
}

template <class W>
inline bool canPassThrough(W &world, const Fluid &self, const Fluid &fluid,
                           Pos sourcePos, const BlockState &sourceState,
                           Direction direction, Pos testPos,
                           const BlockState &testState,
                           const FluidState &testFluidState) {
  return canMaybePassThrough(world, self, sourcePos, sourceState, direction,
                             testPos, testState, testFluidState) &&
         canHoldSpecificFluid(world, testPos, testState, fluid);
}

template <class W>
inline bool isWaterHoleImpl(W &world, const Fluid &self, const Fluid &flowing,
                            Pos topPos, const BlockState &topState,
                            Pos bottomPos, const BlockState &bottomState) {
  if (!fluidCanPassThroughWallT(world, Direction::Down, topPos, topState,
                                bottomPos, bottomState))
    return false;
  const FluidState below = fluidStateOf(bottomState);
  if (below.getType().isSame(self))
    return true;
  return canHoldFluid(world, bottomPos, bottomState, flowing);
}

template <class W>
inline bool isWaterHoleImpl(W &world, const Fluid &self, Pos topPos,
                            const BlockState &topState, Pos bottomPos,
                            const BlockState &bottomState) {
  return isWaterHoleImpl(world, self, *familyOf(self).flowing, topPos, topState,
                         bottomPos, bottomState);
}

template <class W> class SpreadContext {
public:
  SpreadContext(W &world, Pos origin, const Fluid &self)
      : world_(world), origin_(origin), self_(self),
        flowing_(*familyOf(self).flowing),
        slopeDist_(slopeFindDistance(world, self)),
        radius_(slopeDist_ + 1) {
    knownStates_.fill(false);
    knownHoles_.fill(false);
  }

  const Fluid &flowing() const noexcept { return flowing_; }
  int slopeDistance() const noexcept { return slopeDist_; }

  BlockState getBlockState(Pos pos) {
    const int index = indexOf(pos);
    if (index < 0)
      return world_.getBlock(pos);
    const auto cell = static_cast<std::size_t>(index);
    if (!knownStates_[cell]) {
      states_[cell] = world_.getBlock(pos);
      knownStates_[cell] = true;
    }
    return states_[cell];
  }

  bool isHole(Pos pos) {
    const int index = indexOf(pos);
    if (index >= 0) {
      const auto cell = static_cast<std::size_t>(index);
      if (knownHoles_[cell])
        return holes_[cell];
    }
    const BlockState state = getBlockState(pos);
    const Pos below = pos.relative(Direction::Down);
    const BlockState belowState = world_.getBlock(below);
    const bool hole = isWaterHole(pos, state, below, belowState);
    if (index >= 0) {
      const auto cell = static_cast<std::size_t>(index);
      holes_[cell] = hole;
      knownHoles_[cell] = true;
    }
    return hole;
  }

private:
  int indexOf(Pos pos) const {
    const int dx = pos.x - origin_.x;
    const int dz = pos.z - origin_.z;
    if (radius_ > kSpreadCacheRadius || dx < -radius_ || dx > radius_ ||
        dz < -radius_ || dz > radius_)
      return -1;
    return (dx + radius_) * kSpreadCacheWidth + (dz + radius_);
  }

  bool isWaterHole(Pos topPos, const BlockState &topState, Pos bottomPos,
                   const BlockState &bottomState) {
    return isWaterHoleImpl(world_, self_, flowing_, topPos, topState, bottomPos,
                           bottomState);
  }

  W &world_;
  Pos origin_;
  const Fluid &self_;
  const Fluid &flowing_;
  int slopeDist_;
  int radius_;
  std::array<BlockState, kSpreadCacheCells> states_{};
  std::array<bool, kSpreadCacheCells> knownStates_{};
  std::array<bool, kSpreadCacheCells> holes_{};
  std::array<bool, kSpreadCacheCells> knownHoles_{};
};

template <class W>
inline int getSlopeDistance(W &world, const Fluid &self, Pos pos, int pass,
                            Direction from, const BlockState &state,
                            SpreadContext<W> &context) {
  int lowest = 1000;
  const Fluid &flowing = context.flowing();
  const int maxPass = context.slopeDistance();
  for (Direction direction : {Direction::North, Direction::South,
                              Direction::West, Direction::East}) {
    if (direction == from)
      continue;
    const Pos testPos = pos.relative(direction);
    const BlockState testState = context.getBlockState(testPos);
    const FluidState testFluidState = fluidStateOf(testState);
    if (!canPassThrough(world, self, flowing, pos, state, direction, testPos,
                        testState, testFluidState))
      continue;
    if (context.isHole(testPos))
      return pass;
    if (pass < maxPass) {
      const int v = getSlopeDistance(world, self, testPos, pass + 1,
                                     opposite(direction), testState, context);
      if (v < lowest)
        lowest = v;
    }
  }
  return lowest;
}

template <class W>
inline int sourceNeighborCount(W &world, const Fluid &self, Pos pos) {
  int count = 0;
  for (Direction direction : {Direction::North, Direction::South,
                              Direction::West, Direction::East})
    if (isSourceBlockOfThisType(
            fluidStateOf(world.getBlock(pos.relative(direction))), self))
      ++count;
  return count;
}

template <class W>
inline bool applySpreadTo(W &world, Pos pos, const BlockState &state,
                          Direction direction, const FluidState &target,
                          const Fluid &self) {
  if (direction == Direction::Down && fluidHasTag(self, FluidTag::Lava) &&
      fluidHasTag(fluidStateOf(world.getBlock(pos)).getType(),
                  FluidTag::Water)) {
    if (isLiquidBlock(state)) {
#ifdef TUFF_CARPET
      const Block &rock = formsDeepslate(world, pos) ? Blocks::DEEPSLATE : Blocks::STONE;
#else
      const Block &rock = Blocks::STONE;
#endif
      const bool changed = world.setBlock(pos, rock.defaultState(), 3);
      FluidWorldTraits<W>::levelEvent(world, kLevelEventLavaFizz, pos, 0);
      return changed;
    }
    FluidWorldTraits<W>::levelEvent(world, kLevelEventLavaFizz, pos, 0);
    return false;
  }
  if (state.block().isLiquidContainer())
    return placeLiquidT(world, pos, state, target);
  if (!state.isAir()) {
    if (self.isSame(Fluids::water())) {
      FluidWorldTraits<W>::dropBlockLoot(world, pos, state);
    } else if (fluidHasTag(self, FluidTag::Lava)) {
      FluidWorldTraits<W>::levelEvent(world, kLevelEventLavaFizz, pos, 0);
    }
  }
  return world.setBlock(pos, target.getType().createLegacyBlock(target), 3);
}

template <class W>
inline void spreadTo(W &world, Pos pos, const BlockState &state,
                     Direction direction, const FluidState &target,
                     const Fluid &self) {
  if constexpr (requires { FluidWorldTraits<W>::spreadTo(
                    world, pos, state, direction, target, self); })
    FluidWorldTraits<W>::spreadTo(world, pos, state, direction, target, self);
  else
    applySpreadTo(world, pos, state, direction, target, self);
}

template <class W>
inline SpreadResult getSpread(W &world, Pos pos, const BlockState &state,
                              const Fluid &self) {
  int lowest = 1000;
  SpreadResult result;
  SpreadContext<W> context(world, pos, self);
  for (Direction direction : {Direction::North, Direction::South,
                              Direction::West, Direction::East}) {
    const Pos testPos = pos.relative(direction);
    const BlockState testState = context.getBlockState(testPos);
    const FluidState testFluidState = fluidStateOf(testState);
    if (!canMaybePassThrough(world, self, pos, state, direction, testPos,
                             testState, testFluidState))
      continue;
    const FluidState newFluid =
        fluidNewLiquidT(world, testPos, testState, self);
    if (!canHoldSpecificFluid(world, testPos, testState, newFluid.getType()))
      continue;
    int distance;
    if (context.isHole(testPos))
      distance = 0;
    else
      distance = getSlopeDistance(world, self, testPos, 1, opposite(direction),
                                  testState, context);
    if (distance < lowest)
      result.clear();
    if (distance <= lowest) {
      if (canBeReplacedWith(testFluidState, world, testPos,
                            newFluid.getType(), direction))
        result.append(direction, newFluid);
      lowest = distance;
    }
  }
  return result;
}

template <class W>
inline void spreadToSides(W &world, Pos pos, const FluidState &state,
                          const BlockState &blockState, const Fluid &self) {
  int neighbor = state.getAmount() - dropOff(world, self);
  if (state.isFalling())
    neighbor = 7;
  if (neighbor <= 0)
    return;
  const auto spreads = getSpread(world, pos, blockState, self);
  for (std::size_t i = 0; i < spreads.size(); ++i) {
    const Direction spread = spreads.direction(i);
    const FluidState &newNeighborFluid = spreads.fluid(i);
    const Pos neighborPos = pos.relative(spread);
    spreadTo(world, neighborPos, world.getBlock(neighborPos), spread,
             newNeighborFluid, self);
  }
}

template <class W>
inline void requestFluidTick(W &world, Pos pos, const FluidState &fluid) {
  if (fluid.isEmpty())
    return;
  world.scheduleFluidTick(pos, FluidRef(fluid.getType()),
                          tickDelay(world, fluid.getType()));
}

} // namespace detail

// ---------------------------------------------------------------------------
// 公共模板化模拟入口
// ---------------------------------------------------------------------------
template <class W>
inline bool fluidCanPassThroughWallT(W &world, Direction direction,
                                     Pos sourcePos,
                                     const BlockState &sourceState,
                                     Pos targetPos,
                                     const BlockState &targetState) {
  const bool sourceDynamic = sourceState.is(Blocks::MOVING_PISTON);
  const bool targetDynamic = targetState.is(Blocks::MOVING_PISTON);
  VoxelShape sourceTmp, targetTmp;
  const VoxelShape *targetShape = &collisionShape(targetState);
  if (targetDynamic) {
    targetTmp = FluidWorldTraits<W>::collisionShape(world, targetPos,
                                                    targetState);
    targetShape = &targetTmp;
  }
  if (detail::isFullCube(*targetShape))
    return false;
  const VoxelShape *sourceShape = &collisionShape(sourceState);
  if (sourceDynamic) {
    sourceTmp = FluidWorldTraits<W>::collisionShape(world, sourcePos,
                                                    sourceState);
    sourceShape = &sourceTmp;
  }
  if (detail::isFullCube(*sourceShape))
    return false;
  if (sourceShape->empty() && targetShape->empty())
    return true;

  const bool cacheable = !sourceDynamic && !targetDynamic;
  detail::SharedFaceCacheEntry *entry = nullptr;
  if (cacheable) {
    entry = &detail::sharedFaceCache()[detail::sharedFaceSlot(
        sourceState.id(), targetState.id(), direction)];
    if (entry->valid && entry->source == sourceState.id() &&
        entry->target == targetState.id() && entry->direction == direction)
      return entry->pass;
  }
  const bool pass =
      !detail::mergedFaceOccludes(*sourceShape, *targetShape, direction);
  if (entry) {
    *entry = detail::SharedFaceCacheEntry{sourceState.id(), targetState.id(),
                                          direction, pass, true};
  }
  return pass;
}

template <class W>
inline float fluidHeightT(W &world, Pos pos, const FluidState &state) {
  if (state.isEmpty())
    return 0.0f;
  const FluidState above =
      fluidStateOf(world.getBlock(pos.relative(Direction::Up)));
  if (above.getType().isSame(state.getType()))
    return 1.0f;
  return state.getOwnHeight();
}

template <class W>
inline FluidState fluidNewLiquidT(W &world, Pos pos,
                                  const BlockState &blockState,
                                  const Fluid &self) {
  int highestNeighbor = 0;
  int neighbourSources = 0;
  for (Direction direction : {Direction::North, Direction::South,
                              Direction::West, Direction::East}) {
    const Pos relativePos = pos.relative(direction);
    const BlockState neighborState = world.getBlock(relativePos);
    const FluidState fluidState = fluidStateOf(neighborState);
    if (!fluidState.getType().isSame(self))
      continue;
    if (!fluidCanPassThroughWallT(world, direction, pos, blockState,
                                  relativePos, neighborState))
      continue;
    if (fluidState.isSource())
      ++neighbourSources;
    highestNeighbor = std::max<int>(highestNeighbor, fluidState.getAmount());
  }
  if (neighbourSources >= 2 && detail::fluidCanConvertToSource(world, self)) {
    const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
    const FluidState belowFluid = fluidStateOf(belowState);
    const bool belowLegacySolid = blocksMotion(belowState) ||
                                  belowState.is(Blocks::COBWEB) ||
                                  belowState.is(Blocks::BAMBOO_SAPLING);
    if (belowLegacySolid || detail::isSourceBlockOfThisType(belowFluid, self))
      return detail::getSource(self, false);
  }
  const Pos abovePos = pos.relative(Direction::Up);
  const BlockState aboveState = world.getBlock(abovePos);
  const FluidState aboveFluid = fluidStateOf(aboveState);
  if (!aboveFluid.isEmpty() && aboveFluid.getType().isSame(self) &&
      fluidCanPassThroughWallT(world, Direction::Up, pos, blockState,
                               abovePos, aboveState))
    return detail::getFlowing(self, 8, true);
  const int amount = highestNeighbor - detail::dropOff(world, self);
  if (amount <= 0)
    return FluidState();
  return detail::getFlowing(self, amount, false);
}

template <class W>
inline void fluidSpreadT(W &world, Pos pos, const BlockState &blockState,
                         const FluidState &state) {
  if (state.isEmpty())
    return;
  const Fluid &self = state.getType();
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  const FluidState belowFluid = fluidStateOf(belowState);
  if (detail::canMaybePassThrough(world, self, pos, blockState, Direction::Down,
                                  belowPos, belowState, belowFluid)) {
    const FluidState newBelowFluid =
        fluidNewLiquidT(world, belowPos, belowState, self);
    const Fluid &newBelowFluidType = newBelowFluid.getType();
    if (detail::canBeReplacedWith(belowFluid, world, belowPos,
                                  newBelowFluidType, Direction::Down) &&
        detail::canHoldSpecificFluid(world, belowPos, belowState,
                                     newBelowFluidType)) {
      detail::spreadTo(world, belowPos, belowState, Direction::Down,
                       newBelowFluid, self);
      if (detail::sourceNeighborCount(world, self, pos) >= 3)
        detail::spreadToSides(world, pos, state, blockState, self);
      return;
    }
  }
  if (state.isSource() ||
      !detail::isWaterHoleImpl(world, self, pos, blockState, belowPos,
                               belowState))
    detail::spreadToSides(world, pos, state, blockState, self);
}

template <class W>
inline bool liquidShouldSpreadLiquidT(W &world, Pos pos,
                                      const BlockState &state) {
  const FluidState fluid = fluidStateOf(state);
  if (!fluidHasTag(fluid.getType(), FluidTag::Lava))
    return true;
  const bool overSoulSoil =
      world.getBlock(pos.relative(Direction::Down)).is(Blocks::SOUL_SOIL);
  for (Direction direction : {Direction::Down, Direction::South,
                              Direction::North, Direction::East,
                              Direction::West}) {
    const Pos neighborPos = pos.relative(opposite(direction));
    if (fluidHasTag(fluidStateOf(world.getBlock(neighborPos)).getType(),
                    FluidTag::Water)) {
      const FluidState current = fluidStateOf(world.getBlock(pos));
      BlockState convertTo = current.isSource() ? Blocks::OBSIDIAN.defaultState()
                                                : Blocks::COBBLESTONE.defaultState();
#ifdef TUFF_CARPET
      if (!current.isSource() && formsDeepslate(world, pos))
        convertTo = Blocks::COBBLED_DEEPSLATE.defaultState();
#endif
      world.setBlock(pos, convertTo, 3);
      FluidWorldTraits<W>::levelEvent(world, kLevelEventLavaFizz, pos, 0);
      return false;
    }
    if (overSoulSoil && world.getBlock(neighborPos).is(Blocks::BLUE_ICE)) {
      world.setBlock(pos,
                     Blocks::BASALT.defaultState().with(PropertyKind::Axis,
                                                        std::uint8_t{1}),
                     3);
      FluidWorldTraits<W>::levelEvent(world, kLevelEventLavaFizz, pos, 0);
      return false;
    }
  }
#ifdef TUFF_CARPET
  // LiquidBlock_renewableBlackstoneMixin runs after water and basalt.
  if (carpet::renewableBlackstone) {
    bool converted = false;
    for (Direction d : {Direction::Up, Direction::North, Direction::South,
                        Direction::West, Direction::East}) {
      if (world.getBlock(pos.relative(d)).is(Blocks::BLUE_ICE)) {
        world.setBlock(pos, Blocks::BLACKSTONE.defaultState(), 3);
        FluidWorldTraits<W>::levelEvent(world, kLevelEventLavaFizz, pos, 0);
        converted = true;
      }
    }
    if (converted)
      return false;
  }
#endif
  return true;
}

template <class W>
inline void fluidTickT(W &world, Pos pos, const BlockState &blockState,
                       const FluidState &state) {
  FluidState current = state;
  BlockState currentBlock = blockState;
  if (!current.isSource()) {
    const FluidState newFluidState =
        fluidNewLiquidT(world, pos, world.getBlock(pos), current.getType());
    const int tickDelay = detail::computeSpreadDelay(
        world, pos, current.getType(), state, newFluidState);
    if (newFluidState.isEmpty()) {
      current = newFluidState;
      currentBlock = Blocks::AIR.defaultState();
      world.setBlock(pos, currentBlock, 3);
    } else if (!(newFluidState == current)) {
      current = newFluidState;
      currentBlock = newFluidState.getType().createLegacyBlock(current);
      world.setBlock(pos, currentBlock, 3);
      world.scheduleFluidTick(pos, FluidRef(current.getType()), tickDelay);
    }
  }
  fluidSpreadT(world, pos, currentBlock, current);
}

template <class W>
inline Vec3 fluidFlowT(W &world, Pos pos, const FluidState &state) {
  const Fluid &self = state.getType();
  double flowX = 0.0;
  double flowZ = 0.0;
  for (Direction direction : {Direction::North, Direction::South,
                              Direction::West, Direction::East}) {
    const Pos neighborPos = pos.relative(direction);
    const FluidState neighborFluid = fluidStateOf(world.getBlock(neighborPos));
    if (!(neighborFluid.isEmpty() || neighborFluid.getType().isSame(self)))
      continue;
    float neighborHeight = neighborFluid.getOwnHeight();
    float distance = 0.0f;
    if (neighborHeight == 0.0f) {
      if (!blocksMotion(world.getBlock(neighborPos))) {
        const Pos belowNeighbor = neighborPos.relative(Direction::Down);
        const FluidState belowNeighborState =
            fluidStateOf(world.getBlock(belowNeighbor));
        if (belowNeighborState.isEmpty() ||
            belowNeighborState.getType().isSame(self)) {
          neighborHeight = belowNeighborState.getOwnHeight();
          if (neighborHeight > 0.0f)
            distance = state.getOwnHeight() - (neighborHeight - 0.8888889f);
        }
      }
    } else {
      distance = state.getOwnHeight() - neighborHeight;
    }
    if (distance != 0.0f) {
      const int stepX = direction == Direction::West    ? -1
                        : direction == Direction::East  ? 1
                                                        : 0;
      const int stepZ = direction == Direction::North   ? -1
                        : direction == Direction::South ? 1
                                                        : 0;
      flowX += stepX * distance;
      flowZ += stepZ * distance;
    }
  }
  Vec3 flow{flowX, 0.0, flowZ};
  if (state.isFalling()) {
    const auto isSolidFace = [&](Pos p, Direction direction) {
      const BlockState blockState = world.getBlock(p);
      if (fluidStateOf(blockState).getType().isSame(self))
        return false;
      if (blockState.is(Blocks::ICE) || blockState.is(Blocks::FROSTED_ICE))
        return false;
      return FluidWorldTraits<W>::faceSturdy(world, p, blockState, direction);
    };
    for (Direction direction : {Direction::North, Direction::South,
                                Direction::West, Direction::East}) {
      const Pos neighborPos = pos.relative(direction);
      if (isSolidFace(neighborPos, direction) ||
          isSolidFace(neighborPos.relative(Direction::Up), direction)) {
        flow = flow.normalize() + Vec3{0.0, -6.0, 0.0};
        break;
      }
    }
  }
  return flow.normalize();
}

template <class W>
inline int fluidSpreadDelayT(W &world, Pos pos, const Fluid &self,
                             const FluidState &oldState,
                             const FluidState &newState) {
  return detail::computeSpreadDelay(world, pos, self, oldState, newState);
}

template <class W>
inline bool placeLiquidT(W &world, Pos pos, const BlockState &state,
                         const FluidState &fluidState) {
  if (detail::isNonFillableLiquidContainer(state) || waterloggedOf(state) ||
      !fluidState.is(Fluids::water()))
    return false;
  world.setBlock(pos, state.with(PropertyKind::Waterlogged, std::uint8_t{1}),
                 3);
  world.scheduleFluidTick(pos, FluidRef(fluidState.getType()),
                          detail::tickDelay(world, fluidState.getType()));
  if (state.is(Blocks::DRIED_GHAST)) {
    FluidWorldTraits<W>::playSound(
        world, "minecraft:block.dried_ghast.place_in_water", pos, 1.0f, 1.0f);
  }
  return true;
}

template <class W>
inline void liquidOnPlaceT(W &world, Pos pos, const BlockState &state) {
  if (!isLiquidBlock(state))
    return;
  if (!liquidShouldSpreadLiquidT(world, pos, state))
    return;
  detail::requestFluidTick(world, pos, fluidStateOf(state));
}

template <class W>
inline void liquidNeighborChangedT(W &world, Pos pos, const BlockState &state) {
  if (!isLiquidBlock(state))
    return;
  if (!liquidShouldSpreadLiquidT(world, pos, state))
    return;
  detail::requestFluidTick(world, pos, fluidStateOf(state));
}

template <class W>
inline void liquidUpdateShapeT(W &world, Pos pos, const BlockState &state,
                               const BlockState &neighbor) {
  if (!isLiquidBlock(state))
    return;
  const FluidState self = fluidStateOf(state);
  if (!self.isSource() && !fluidStateOf(neighbor).isSource())
    return;
  detail::requestFluidTick(world, pos, self);
}

} // namespace tuff::fluid_sim
