#pragma once
// 方块家族内部共享头：提供 SIOF 安全的函数指针绑定表与跨家族共享的轻量辅助函数。
// 仅限 `src/world/block/` 内部使用，不对外暴露。

#include "world/block/placement_directions.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"

#include "parallel_hashmap/phmap.h"

#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace tuff::detail {

using BlockBehavioursBinderFn = void (*)(Block &, BlockBehaviours &);
using BlockInteractionBinderFn = void (*)(Block &, BlockInteractionBehaviours &);

struct BlockBehavioursEntry {
  const Block *block;
  BlockBehavioursBinderFn bind;
};

struct BlockInteractionEntry {
  const Block *block;
  BlockInteractionBinderFn bind;
};

// SIOF 安全表构建：仅以 `&Blocks::*` 链接期地址作键，不在静态初始化期解引用未构造的 `Block`。
template <class Entry>
inline auto buildBinderMap(std::span<const Entry> entries) {
  phmap::flat_hash_map<const Block *, decltype(entries.front().bind)> map;
  map.reserve(entries.size());
  for (const auto &entry : entries)
    map.emplace(entry.block, entry.bind);
  return map;
}

template <class Map, class Target>
inline bool bindFromMap(const Map &map, Block &block, Target &target) {
  if (const auto it = map.find(&block); it != map.end()) {
    it->second(block, target);
    return true;
  }
  return false;
}

inline constexpr std::array<Direction, 6> kAllDirections{
    Direction::Down, Direction::Up, Direction::North,
    Direction::South, Direction::West, Direction::East};

inline constexpr std::array<Direction, 4> kHorizontalDirections{
    Direction::North, Direction::East, Direction::South, Direction::West};

inline bool isInsideWorldY(const World &world, int y) noexcept {
  return y >= world.minY() && y < world.maxY();
}

inline std::string_view intDigitView(int value) noexcept {
  static constexpr std::array<std::string_view, 26> kInts{
      "0",  "1",  "2",  "3",  "4",  "5",  "6",  "7",  "8",
      "9",  "10", "11", "12", "13", "14", "15", "16", "17",
      "18", "19", "20", "21", "22", "23", "24", "25"};
  return (value >= 0 && value < static_cast<int>(kInts.size()))
             ? kInts[static_cast<std::size_t>(value)]
             : std::string_view{};
}

inline int parseIntView(std::string_view view, int fallback = 0) noexcept {
  if (view.empty())
    return fallback;
  int out = 0;
  for (char c : view) {
    if (c < '0' || c > '9')
      return fallback;
    out = out * 10 + (c - '0');
  }
  return out;
}

inline int parseIntProp(const BlockState &state, std::string_view key,
                        int fallback) noexcept {
  return parseIntView(state.getView(key), fallback);
}

inline Direction clockwise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::East;
  case Direction::East:
    return Direction::South;
  case Direction::South:
    return Direction::West;
  case Direction::West:
    return Direction::North;
  default:
    return d;
  }
}

inline Direction counterClockwise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::West;
  case Direction::West:
    return Direction::South;
  case Direction::South:
    return Direction::East;
  case Direction::East:
    return Direction::North;
  default:
    return d;
  }
}

inline std::string_view facePropertyName(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return "north";
  case Direction::South:
    return "south";
  case Direction::West:
    return "west";
  case Direction::East:
    return "east";
  case Direction::Up:
    return "up";
  default:
    return {};
  }
}

inline std::string_view multifaceFacePropertyName(Direction d) noexcept {
  switch (d) {
  case Direction::Down:
    return "down";
  case Direction::Up:
    return "up";
  case Direction::North:
    return "north";
  case Direction::South:
    return "south";
  case Direction::West:
    return "west";
  case Direction::East:
    return "east";
  }
  return {};
}

inline void fisherYatesShuffleDirections(std::array<Direction, 6> &dirs,
                                         Random &random) {
  for (int i = static_cast<int>(dirs.size()) - 1; i > 0; --i) {
    const int j = random.nextInt(i + 1);
    std::swap(dirs[static_cast<std::size_t>(i)],
              dirs[static_cast<std::size_t>(j)]);
  }
}

inline BlockState applyStandardWaterlogging(const World &world, Pos target,
                                            BlockState state) {
  if (state.block().isWaterloggedHost()) {
    const bool wet = fluidStateOf(world.getBlock(target)).is(Fluids::water());
    state = state.with(PropertyKind::Waterlogged,
                       wet ? std::uint8_t{1} : std::uint8_t{0});
  }
  return state;
}

inline std::array<Direction, 6>
orderedPlacementDirections(const BlockPlaceContext &ctx) {
  auto directions = placementDirections(ctx);
  if (ctx.targetPos != ctx.clickedPos) {
    auto it = std::find(directions.begin(), directions.end(),
                        opposite(ctx.clickedFace));
    if (it != directions.end())
      std::rotate(directions.begin(), it, it + 1);
  }
  return directions;
}

inline bool isTopHalfPlacement(const BlockPlaceContext &ctx) noexcept {
  return ctx.clickedFace == Direction::Down ||
         (ctx.clickedFace != Direction::Up && ctx.hitY > 0.5);
}

inline std::optional<BlockState>
neighborShapeInitGetStateForPlacement(World &world, const Block &block,
                                      const BlockPlaceContext &ctx) {
  BlockState state =
      world.updateFromNeighbourShapes(ctx.targetPos, block.defaultState());
  return applyStandardWaterlogging(world, ctx.targetPos, state);
}

// 对应 `Level.destroyBlock(pos, drop)` 的方块侧子集：按 `drop` 决定是否走战利品
// 表，然后写回该位置所属流体的遗留方块（`Level.java:276-300`）。
inline void destroyBlockWithFluidFallback(World &world, Pos pos, bool drop) {
  const BlockState current = world.getBlock(pos);
  if (current.isAir())
    return;
  if (!current.is(Blocks::FIRE) && !current.is(Blocks::SOUL_FIRE))
    world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, pos,
                               current);
  if (drop)
    world.dropBlockLoot(pos, current);
  const FluidState fluidState = fluidStateOf(current);
  if (world.setBlock(pos, fluidState.getType().createLegacyBlock(fluidState), 3))
    world.gameEvent(GameEventId::BlockDestroy, pos,
                    GameEventContext::of(current));
}

inline bool alwaysBonemealSuccess(World &, Random &, Pos, const BlockState &) {
  return true;
}

inline bool alwaysValidBonemealTarget(const World &, Pos, const BlockState &) {
  return true;
}

// `GrowingPlantBodyBlock.getHeadPos`（`GrowingPlantBodyBlock.java:92-94`）：
// `BlockUtil.getTopConnectedBlock`（`BlockUtil.java:125-136`），沿 `growthDir` 找 `headBlock`。
inline std::optional<Pos> growingPlantHeadPos(const World &world, Pos pos,
                                              const Block &bodyBlock,
                                              const Block &headBlock,
                                              Direction growthDir) {
  const int maxSteps = std::max(0, world.maxY() - world.minY());
  Pos cur = pos;
  for (int i = 0; i < maxSteps; ++i) {
    const Pos next = cur.relative(growthDir);
    if (!isInsideWorldY(world, next.y))
      return std::nullopt;
    const BlockState s = world.getBlock(next);
    if (s.is(headBlock))
      return next;
    if (!s.is(bodyBlock))
      return std::nullopt;
    cur = next;
  }
  return std::nullopt;
}

// Phase A 家族绑定入口：
void bindFireBlockBehaviours(Block &block, BlockBehaviours &b);

void bindDripstoneAndCrystalRandomTick(Block &block, BlockBehaviours &b);

void bindCropAndStemBehaviours(Block &block, BlockBehaviours &b);
void bindCropAndStemRandomTick(Block &block, BlockBehaviours &b);
void bindCropAndStemInteractions(Block &block, BlockInteractionBehaviours &i);

void bindPlantAndFloraBehaviours(Block &block, BlockBehaviours &b);
void bindPlantAndFloraRandomTick(Block &block, BlockBehaviours &b);
void bindPlantAndFloraInteractions(Block &block, BlockInteractionBehaviours &i);

void bindGrowingPlantBehaviours(Block &block, BlockBehaviours &b);
void bindGrowingPlantRandomTick(Block &block, BlockBehaviours &b);
void bindGrowingPlantInteractions(Block &block, BlockInteractionBehaviours &i);

// Phase B 家族绑定入口：
void bindAquaticBlockBehaviours(Block &block, BlockBehaviours &b);
void bindAquaticRandomTick(Block &block, BlockBehaviours &b);
void bindAquaticInteractions(Block &block, BlockInteractionBehaviours &i);

void bindBuildingBlockBehaviours(Block &block, BlockBehaviours &b);
void bindBuildingInteractions(Block &block, BlockInteractionBehaviours &i);
BlockState fallingBlockUpdateShape(World &world, Pos p, const BlockState &state,
                                   Direction, Pos, const BlockState &);

void bindDecorAndFurnitureBehaviours(Block &block, BlockBehaviours &b);
void bindDecorAndFurnitureRandomTick(Block &block, BlockBehaviours &b);
void bindDecorAndFurnitureInteractions(Block &block,
                                       BlockInteractionBehaviours &i);
void bindDecorAndFurnitureEntityBehaviours(Block &block,
                                           BlockEntityBehaviours &e);

// Instantiate beside the native trait specializations.
void bindPistonBehaviours(const Block &block, BlockBehaviours &b);
void bindRailBehaviours(BlockBehaviours &b);
void bindMechanismAndMiscBehaviours(Block &block, BlockBehaviours &b);
void bindMechanismAndMiscRandomTick(Block &block, BlockBehaviours &b);
void bindMechanismAndMiscInteractions(Block &block,
                                      BlockInteractionBehaviours &i);

void bindSculkBlockBehaviours(Block &block, BlockBehaviours &b);
void bindSculkEntityBehaviours(Block &block, BlockEntityBehaviours &e);
void bindCropEntityBehaviours(Block &block, BlockEntityBehaviours &e);
void bindGrowingPlantEntityBehaviours(Block &block, BlockEntityBehaviours &e);
void bindFloraEntityBehaviours(Block &block, BlockEntityBehaviours &e);
void bindSculkInteractionBehaviours(Block &block,
                                    BlockInteractionBehaviours &i);
void bindSculkRedstoneBehaviours(Block &block, BlockSignalBehaviours &s);

void bindDripstoneAndCrystalBehaviours(Block &block, BlockBehaviours &b);
void bindDripstoneAndCrystalInteractions(Block &block,
                                         BlockInteractionBehaviours &i);

void bindSignAndCopperBehaviours(Block &block, BlockBehaviours &b);
void bindSignAndCopperRandomTick(Block &block, BlockBehaviours &b);
void bindSignAndCopperInteractions(Block &block,
                                   BlockInteractionBehaviours &i);

void turtleEggStepOn(World &world, Pos pos, const BlockState &state,
                     Entity &entity);
void turtleEggFallOn(World &world, Pos pos, const BlockState &state,
                     Entity &entity, double fallDistance);
void frogspawnEntityInside(World &world, Pos pos, const BlockState &state,
                           Entity &entity, InsideBlockEffectApplier &applier,
                           bool isPrecise);

void cauldronReceiveDrip(World &world, Pos pos, const Fluid &fluid);
void bigDripleafOnProjectileHit(World &world, Pos pos, const BlockState &state);
void bigDripleafEntityInside(World &world, Pos pos, const BlockState &state,
                             Entity &entity);
void turnToDirtWithoutSource(World &world, Pos pos);

} // namespace tuff::detail
