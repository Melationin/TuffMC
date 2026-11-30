// 建筑结构家族：`Slab`、`Stair`、`Fence`、`FenceGate`、`Wall`、`IronBars`、`Door`、
// `TrapDoor`、`Carpet`、`RotatedPillar`、`Scaffolding`、`FallingBlock`、`Bed`。

#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace tuff {
namespace {

float deterministicBuildingSoundUnit(Pos pos, std::int64_t gameTime) noexcept {
  std::uint64_t x = static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) |
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.y)) << 21) |
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z)) << 42);
  x ^= static_cast<std::uint64_t>(gameTime) * 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  x ^= (x >> 31);
  return static_cast<float>((x >> 40) & 0xFFFFFFu) / static_cast<float>(1u << 24);
}

std::string_view fenceGateSoundId(const BlockState &state, bool open) {
  if (state.is(Blocks::CHERRY_FENCE_GATE)) {
    return open ? "minecraft:block.cherry_wood_fence_gate.open"
                : "minecraft:block.cherry_wood_fence_gate.close";
  }
  if (state.is(Blocks::CRIMSON_FENCE_GATE) ||
      state.is(Blocks::WARPED_FENCE_GATE)) {
    return open ? "minecraft:block.nether_wood_fence_gate.open"
                : "minecraft:block.nether_wood_fence_gate.close";
  }
  if (state.is(Blocks::BAMBOO_FENCE_GATE)) {
    return open ? "minecraft:block.bamboo_wood_fence_gate.open"
                : "minecraft:block.bamboo_wood_fence_gate.close";
  }
  return open ? "minecraft:block.fence_gate.open"
              : "minecraft:block.fence_gate.close";
}

std::string_view doorSoundId(const BlockState &state, bool open) {
  if (state.is(Blocks::IRON_DOOR)) {
    return open ? "minecraft:block.iron_door.open"
                : "minecraft:block.iron_door.close";
  }
  if (state.block().shortName().ends_with("copper_door")) {
    return open ? "minecraft:block.copper_door.open"
                : "minecraft:block.copper_door.close";
  }
  if (state.is(Blocks::CHERRY_DOOR)) {
    return open ? "minecraft:block.cherry_wood_door.open"
                : "minecraft:block.cherry_wood_door.close";
  }
  if (state.is(Blocks::CRIMSON_DOOR) || state.is(Blocks::WARPED_DOOR)) {
    return open ? "minecraft:block.nether_wood_door.open"
                : "minecraft:block.nether_wood_door.close";
  }
  if (state.is(Blocks::BAMBOO_DOOR)) {
    return open ? "minecraft:block.bamboo_wood_door.open"
                : "minecraft:block.bamboo_wood_door.close";
  }
  return open ? "minecraft:block.wooden_door.open"
              : "minecraft:block.wooden_door.close";
}

std::string_view trapdoorSoundId(const BlockState &state, bool open) {
  if (state.is(Blocks::IRON_TRAPDOOR)) {
    return open ? "minecraft:block.iron_trapdoor.open"
                : "minecraft:block.iron_trapdoor.close";
  }
  if (state.block().shortName().ends_with("copper_trapdoor")) {
    return open ? "minecraft:block.copper_trapdoor.open"
                : "minecraft:block.copper_trapdoor.close";
  }
  if (state.is(Blocks::CHERRY_TRAPDOOR)) {
    return open ? "minecraft:block.cherry_wood_trapdoor.open"
                : "minecraft:block.cherry_wood_trapdoor.close";
  }
  if (state.is(Blocks::CRIMSON_TRAPDOOR) || state.is(Blocks::WARPED_TRAPDOOR)) {
    return open ? "minecraft:block.nether_wood_trapdoor.open"
                : "minecraft:block.nether_wood_trapdoor.close";
  }
  if (state.is(Blocks::BAMBOO_TRAPDOOR)) {
    return open ? "minecraft:block.bamboo_wood_trapdoor.open"
                : "minecraft:block.bamboo_wood_trapdoor.close";
  }
  return open ? "minecraft:block.wooden_trapdoor.open"
              : "minecraft:block.wooden_trapdoor.close";
}

// ---- BlockBehaviours ----
void fallingBlockOnPlace(World &world, Pos p, const BlockState &state,
                         const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state))
    world.scheduleTick(p, state.block(), 2);
}

BlockState fallingBlockUpdateShape(World &world, Pos p, const BlockState &state,
                                   Direction, Pos, const BlockState &) {
  // FallingBlock.updateShape schedules on every direction, even if the block
  // currently has support. Scheduled-tick deduplication preserves the first due time.
  world.scheduleTick(p, state.block(), 2);
  return state;
}

bool fallingBlockIsFree(const World &world, const BlockState &state) {
  return state.isAir() ||
         world.hasBlockTag(state, "minecraft:fire").value_or(false) ||
         isLiquidBlock(state) || state.block().metadata().replaceable ||
         isReplaceable(state);
}

void fallingBlockTick(World &world, Pos pos, const BlockState &s, Random &) {
  if (pos.y >= world.minY() &&
      fallingBlockIsFree(world, world.getBlock(pos.relative(Direction::Down))))
    FallingBlockEntity::fall(world, pos, s);
}

void fenceGateNeighborChanged(World &world, Pos p, const BlockState &state,
                              const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(p);
  const bool powered = poweredOf(state);
  if (signal != powered) {
    world.setBlock(p,
                   state
                       .with(PropertyKind::Powered,
                             signal ? std::uint8_t{1} : std::uint8_t{0})
                       .with(PropertyKind::Open,
                             signal ? std::uint8_t{1} : std::uint8_t{0}),
                   2);
    if (openOf(state) != signal) {
      const float pitch = world.random.nextFloat() * 0.1f + 0.9f;
      world.playSound(fenceGateSoundId(state, signal), SoundSource::Blocks, p,
                      1.0f, pitch);
      world.gameEvent(signal ? GameEventId::BlockOpen : GameEventId::BlockClose,
                      p);
    }
  }
}

BlockState fenceGateUpdateShape(World &world, Pos p, const BlockState &state,
                                Direction direction, Pos,
                                const BlockState &neighbor) {
  const Direction facing = directionOf(state);
  const bool facingZ =
      facing == Direction::North || facing == Direction::South;
  const bool directionX =
      direction == Direction::East || direction == Direction::West;
  const bool directionZ =
      direction == Direction::North || direction == Direction::South;
  if ((facingZ && directionX) || (!facingZ && directionZ)) {
    const bool inWall =
        isWallBlock(neighbor) ||
        isWallBlock(world.getBlock(p.relative(opposite(direction))));
    return state.with("in_wall", inWall ? "true" : "false");
  }
  return state;
}

BlockState wallBlockUpdateShape(World &world, Pos p, const BlockState &state,
                                Direction direction, Pos,
                                const BlockState &neighbor) {
  if (direction != Direction::Down)
    return wallUpdateShape(world, p, state, direction, neighbor);
  return state;
}

BlockState stairBlockUpdateShape(World &world, Pos p, const BlockState &state,
                                 Direction direction, Pos,
                                 const BlockState &neighbor) {
  return stairUpdateShape(world, p, state, direction, neighbor);
}

BlockState fenceBlockUpdateShape(World &world, Pos p, const BlockState &state,
                                 Direction direction, Pos,
                                 const BlockState &neighbor) {
  return fenceUpdateShape(world, p, state, direction, neighbor);
}

BlockState ironBarsBlockUpdateShape(World &world, Pos p,
                                    const BlockState &state,
                                    Direction direction, Pos,
                                    const BlockState &neighbor) {
  return ironBarsUpdateShape(world, p, state, direction, neighbor);
}

BlockState carpetUpdateShape(World &world, Pos p, const BlockState &state,
                             Direction, Pos, const BlockState &) {
  return world.getBlock(p.relative(Direction::Down)).isAir() ? airState()
                                                             : state;
}

// ---- ScaffoldingBlock ----
int scaffoldingDistance(World &world, Pos pos) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  int distance = 7;
  if (belowState.is(Blocks::SCAFFOLDING)) {
    distance =
        static_cast<int>(propertyValue(belowState, PropertyKind::Distance, 7));
  } else if (faceSturdy(world, belowPos, belowState, Direction::Up)) {
    return 0;
  }
  for (Direction d : detail::kHorizontalDirections) {
    const BlockState relativeState = world.getBlock(pos.relative(d));
    if (!relativeState.is(Blocks::SCAFFOLDING))
      continue;
    const int neighborDistance = static_cast<int>(
        propertyValue(relativeState, PropertyKind::Distance, 7));
    distance = std::min(distance, neighborDistance + 1);
    if (distance == 1)
      break;
  }
  return distance;
}

bool scaffoldingIsBottom(World &world, Pos pos, int distance) {
  return distance > 0 &&
         !world.getBlock(pos.relative(Direction::Down)).is(Blocks::SCAFFOLDING);
}

void scaffoldingTick(World &world, Pos pos, const BlockState &state, Random &) {
  const int distance = scaffoldingDistance(world, pos);
  const BlockState newState =
      state.with(PropertyKind::Distance, static_cast<std::uint8_t>(distance))
          .with(PropertyKind::Bottom,
                scaffoldingIsBottom(world, pos, distance) ? std::uint8_t{1}
                                                          : std::uint8_t{0});
  if (distance == 7) {
    if (static_cast<int>(propertyValue(state, PropertyKind::Distance, 7)) == 7)
      FallingBlockEntity::fall(world, pos, newState);
    else
      detail::destroyBlockWithFluidFallback(world, pos, true);
  } else if (state != newState) {
    world.setBlock(pos, newState, 3);
  }
}

// ---- Interactions ----
bool fenceGateUseWithoutItem(World &world, Pos pos, const BlockState &state,
                             const BlockUseContext &ctx) {
  BlockState next = state;
  if (openOf(state)) {
    next = next.with(PropertyKind::Open, std::uint8_t{0});
  } else {
    if (directionOf(state) == opposite(ctx.playerHorizontalFacing))
      next = next.with("facing", directionName(ctx.playerHorizontalFacing));
    next = next.with(PropertyKind::Open, std::uint8_t{1});
  }
  world.setBlock(pos, next, 10);
  const bool opens = openOf(next);
  const float pitch = world.random.nextFloat() * 0.1f + 0.9f;
  const std::optional<int> excludePlayer =
      (ctx.sourceEntity && ctx.sourceEntity->isPlayer())
          ? std::optional<int>(ctx.sourceEntity->id)
          : std::nullopt;
  world.playSound(fenceGateSoundId(next, opens), SoundSource::Blocks, pos, 1.0f,
                  pitch, excludePlayer);
  world.gameEvent(opens ? GameEventId::BlockOpen : GameEventId::BlockClose,
                  pos, GameEventContext::of(ctx.sourceEntity));
  return true;
}

bool doorUseWithoutItem(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx) {
  if (state.is(Blocks::IRON_DOOR))
    return false;
  const std::uint8_t nextOpen = openOf(state) ? 0 : 1;
  world.setBlock(pos, state.with(PropertyKind::Open, nextOpen), 10);
  const Pos otherHalf = state.getView("half", "lower") == "lower"
                            ? pos.relative(Direction::Up)
                            : pos.relative(Direction::Down);
  const BlockState other = world.getBlock(otherHalf);
  if (other.sameBlock(state))
    world.setBlock(otherHalf, other.with(PropertyKind::Open, nextOpen), 10);
  const float pitch =
      deterministicBuildingSoundUnit(pos, world.gameTime()) * 0.1f + 0.9f;
  const std::optional<int> excludePlayer =
      (ctx.sourceEntity && ctx.sourceEntity->isPlayer())
          ? std::optional<int>(ctx.sourceEntity->id)
          : std::nullopt;
  world.playSound(doorSoundId(state, nextOpen != 0), SoundSource::Blocks, pos,
                  1.0f, pitch, excludePlayer);
  world.gameEvent(nextOpen ? GameEventId::BlockOpen : GameEventId::BlockClose,
                  pos, GameEventContext::of(ctx.sourceEntity));
  return true;
}

bool trapdoorUseWithoutItem(World &world, Pos pos, const BlockState &state,
                            const BlockUseContext &ctx) {
  if (state.is(Blocks::IRON_TRAPDOOR))
    return false;
  const std::uint8_t nextOpen = openOf(state) ? 0 : 1;
  world.setBlock(pos, state.with(PropertyKind::Open, nextOpen), 2);
  if (state.getView("waterlogged", "false") == "true")
    world.scheduleFluidTick(pos, Fluids::water(), 5);
  const float pitch =
      deterministicBuildingSoundUnit(pos, world.gameTime()) * 0.1f + 0.9f;
  const std::optional<int> excludePlayer =
      (ctx.sourceEntity && ctx.sourceEntity->isPlayer())
          ? std::optional<int>(ctx.sourceEntity->id)
          : std::nullopt;
  world.playSound(trapdoorSoundId(state, nextOpen != 0), SoundSource::Blocks,
                  pos, 1.0f, pitch, excludePlayer);
  world.gameEvent(nextOpen ? GameEventId::BlockOpen : GameEventId::BlockClose,
                  pos, GameEventContext::of(ctx.sourceEntity));
  return true;
}

bool slabCanBeReplaced(const BlockState &state, const BlockPlaceContext &ctx) {
  if (!ctx.heldItem || state.getView("type") == "double" ||
      ctx.heldItem->id() != state.block().name())
    return false;
  if (!ctx.replacingClickedOnBlock)
    return true;
  const bool above = ctx.hitY > 0.5;
  const bool bottomSlab = state.getView("type") == "bottom";
  const bool horizontal = ctx.clickedFace == Direction::North ||
                          ctx.clickedFace == Direction::South ||
                          ctx.clickedFace == Direction::East ||
                          ctx.clickedFace == Direction::West;
  return bottomSlab
             ? (ctx.clickedFace == Direction::Up || (above && horizontal))
             : (ctx.clickedFace == Direction::Down || (!above && horizontal));
}

std::optional<BlockState>
slabGetStateForPlacement(World &world, const Block &block,
                         const BlockPlaceContext &ctx) {
  const BlockState existing = world.getBlock(ctx.targetPos);
  if (existing.is(block)) {
    // SlabBlock.getStateForPlacement: merging into a single slab drops
    // waterlogging (double slabs cannot be waterlogged).
    return existing.with("type", "double").with("waterlogged", "false");
  }
  return detail::applyStandardWaterlogging(
      world, ctx.targetPos,
      block.defaultState().with("type", detail::isTopHalfPlacement(ctx)
                                            ? "top"
                                            : "bottom"));
}

std::optional<BlockState>
stairsGetStateForPlacement(World &world, const Block &block,
                           const BlockPlaceContext &ctx) {
  BlockState state =
      block.defaultState()
          .with("facing", directionName(ctx.horizontalFacing))
          .with("half", detail::isTopHalfPlacement(ctx) ? "top" : "bottom");
  state = world.updateFromNeighbourShapes(ctx.targetPos, state);
  return detail::applyStandardWaterlogging(world, ctx.targetPos, state);
}

std::optional<BlockState>
fenceGateGetStateForPlacement(World &world, const Block &block,
                              const BlockPlaceContext &ctx) {
  const bool powered = world.hasNeighborSignal(ctx.targetPos);
  BlockState state =
      block.defaultState()
          .with("facing", directionName(ctx.horizontalFacing))
          .with(PropertyKind::Open, powered ? std::uint8_t{1} : std::uint8_t{0})
          .with(PropertyKind::Powered,
                powered ? std::uint8_t{1} : std::uint8_t{0});
  return world.updateFromNeighbourShapes(ctx.targetPos, state);
}

std::optional<BlockState>
rotatedPillarGetStateForPlacement(World &world, const Block &block,
                                  const BlockPlaceContext &ctx) {
  const char *axis =
      (ctx.clickedFace == Direction::Up || ctx.clickedFace == Direction::Down)
          ? "y"
          : (ctx.clickedFace == Direction::East ||
             ctx.clickedFace == Direction::West)
                ? "x"
                : "z";
  return detail::applyStandardWaterlogging(
      world, ctx.targetPos, block.defaultState().with("axis", axis));
}

} // namespace

namespace detail {

void bindBuildingBlockBehaviours(Block &block, BlockBehaviours &b) {
  if (block.isDoor()) {
    b.neighborChanged = &doorNeighborChanged;
    b.updateShape = &doorUpdateShape;
  } else if (block.isTrapdoor()) {
    b.neighborChanged = &trapdoorNeighborChanged;
  } else if (block.isFenceGate()) {
    b.neighborChanged = &fenceGateNeighborChanged;
    b.updateShape = &fenceGateUpdateShape;
  } else if (block.isWall()) {
    b.updateShape = &wallBlockUpdateShape;
  } else if (block.isStairs()) {
    b.updateShape = &stairBlockUpdateShape;
  } else if (block.isFence()) {
    b.updateShape = &fenceBlockUpdateShape;
  } else if (block.isIronBars()) {
    b.updateShape = &ironBarsBlockUpdateShape;
  } else if (block.isCarpet()) {
    b.updateShape = &carpetUpdateShape;
  }

  if (block.isFalling()) {
    b.onPlace = &fallingBlockOnPlace;
    b.updateShape = &fallingBlockUpdateShape;
    b.tick = &fallingBlockTick;
  }

  static constexpr auto kEntries = std::to_array<BlockBehavioursEntry>({
      {&Blocks::SCAFFOLDING,
       [](Block &, BlockBehaviours &beh) {
         beh.tick = &scaffoldingTick;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  bindFromMap(kMap, block, b);
}

void bindBuildingInteractions(Block &block, BlockInteractionBehaviours &i) {
  if (block.isFenceGate()) {
    i.useWithoutItem = &fenceGateUseWithoutItem;
  } else if (block.isDoor()) {
    i.useWithoutItem = &doorUseWithoutItem;
  } else if (block.isTrapdoor()) {
    i.useWithoutItem = &trapdoorUseWithoutItem;
  } else if (block.isBed()) {
    i.useWithoutItem = [](World &, Pos p, const BlockState &,
                          const BlockUseContext &ctx) {
      if (ctx.sleepInBed)
        ctx.sleepInBed(ctx.userData, p);
      return true;
    };
  }

  if (block.isSlab()) {
    i.canBeReplaced = &slabCanBeReplaced;
    i.getStateForPlacement = &slabGetStateForPlacement;
  } else if (block.isStairs()) {
    i.getStateForPlacement = &stairsGetStateForPlacement;
  } else if (block.isFenceGate()) {
    i.getStateForPlacement = &fenceGateGetStateForPlacement;
  } else if (block.isRotatedPillar()) {
    i.getStateForPlacement = &rotatedPillarGetStateForPlacement;
  } else if (block.isWall() || block.isFence() || block.isIronBars()) {
    i.getStateForPlacement = &neighborShapeInitGetStateForPlacement;
  }

  if (block.isCarpet()) {
    i.canSurvive = [](World &w, Pos p, const BlockState &) {
      return !w.getBlock(p.relative(Direction::Down)).isAir();
    };
  }
}

} // namespace detail
} // namespace tuff
