#include "redstone/world/block/block.hpp"
#include "redstone/core/shapes.hpp"
#include "redstone/world/block/entity/containers.hpp"
#include "redstone/world/block/rail.hpp"
#include "redstone/world/block/redstone.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/fluid/fluid_flow.hpp"
#include "redstone/world/level/world.hpp"
#include "redstone/world/block/block_leaves.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_stack.hpp"
#include "world/block/blocks/block_families_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>

namespace redstone {

std::array<Direction, 6> lookingDirections(float yaw, float pitch) {
  const double yr = yaw * std::numbers::pi / 180.0;
  const double pr = pitch * std::numbers::pi / 180.0;
  const double x = -std::sin(yr) * std::cos(pr);
  const double y = -std::sin(pr);
  const double z = std::cos(yr) * std::cos(pr);
  const auto dx = x > 0.0 ? Direction::East : Direction::West;
  const auto dy = y > 0.0 ? Direction::Up : Direction::Down;
  const auto dz = z > 0.0 ? Direction::South : Direction::North;
  std::array<Direction, 3> first;
  if (std::abs(x) > std::abs(z)) {
    if (std::abs(y) > std::abs(x))
      first = {dy, dx, dz};
    else if (std::abs(z) > std::abs(y))
      first = {dx, dz, dy};
    else
      first = {dx, dy, dz};
  } else {
    if (std::abs(y) > std::abs(z))
      first = {dy, dz, dx};
    else if (std::abs(x) > std::abs(y))
      first = {dz, dx, dy};
    else
      first = {dz, dy, dx};
  }
  return {first[0],           first[1],           first[2],
          opposite(first[2]), opposite(first[1]), opposite(first[0])};
}

namespace {

using detail::alwaysBonemealSuccess;
using detail::alwaysValidBonemealTarget;
using detail::applyStandardWaterlogging;
using detail::growingPlantHeadPos;
using detail::isInsideWorldY;
using detail::parseIntProp;

std::array<Direction, 6>
orderedPlacementDirections(const BlockPlaceContext &ctx) {
  auto directions = lookingDirections(ctx.playerYaw, ctx.playerPitch);
  if (ctx.targetPos != ctx.clickedPos) {
    auto it = std::find(directions.begin(), directions.end(),
                        opposite(ctx.clickedFace));
    if (it != directions.end())
      std::rotate(directions.begin(), it, it + 1);
  }
  return directions;
}

bool isTopHalfPlacement(const BlockPlaceContext &ctx) noexcept {
  return ctx.clickedFace == Direction::Down ||
         (ctx.clickedFace != Direction::Up && ctx.hitY > 0.5);
}

template <bool (*Fn)(World &, Pos, const BlockState &), bool ForceTrue = true>
bool useWithoutItemWrap(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &) {
  const bool ok = Fn(world, pos, state);
  return ForceTrue ? true : ok;
}

template <bool (*Fn)(World &, Pos)>
bool canSurvivePos(World &world, Pos pos, const BlockState &) {
  return Fn(world, pos);
}

// ---- useItemOn ----
bool composterUseItemOn(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx) {
  const int level =
      static_cast<int>(propertyValue(state, PropertyKind::Level, 0));
  if (level < 7 && ctx.heldItem && !ctx.heldItem->empty() &&
      isCompostableItem(ctx.heldItem->id())) {
    const float chance = composterChance(ctx.heldItem->id());
    if ((level == 0 && chance > 0.0f) || world.random.nextDouble() < chance) {
      const int nextLevel = level + 1;
      world.setBlock(
          pos,
          state.with(PropertyKind::Level, static_cast<std::uint8_t>(nextLevel)),
          3);
      if (nextLevel == 7)
        world.scheduleTick(pos, Blocks::COMPOSTER, 20);
    }
    return true;
  }
  return false;
}

// ---- useWithoutItem ----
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
  (void)world.random.nextFloat();
  // TODO: fence gate sound and BLOCK_OPEN/BLOCK_CLOSE game events.
  return true;
}

bool doorUseWithoutItem(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &) {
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
  // TODO: door sound and BLOCK_OPEN/BLOCK_CLOSE game events.
  return true;
}

bool trapdoorUseWithoutItem(World &world, Pos pos, const BlockState &state,
                            const BlockUseContext &) {
  if (state.is(Blocks::IRON_TRAPDOOR))
    return false;
  const std::uint8_t nextOpen = openOf(state) ? 0 : 1;
  world.setBlock(pos, state.with(PropertyKind::Open, nextOpen), 2);
  if (state.getView("waterlogged", "false") == "true")
    world.scheduleFluidTick(pos, Fluids::water(), 5);
  // TODO: trapdoor sound and BLOCK_OPEN/BLOCK_CLOSE game events.
  return true;
}

bool daylightDetectorUseWithoutItem(World &world, Pos pos,
                                    const BlockState &state,
                                    const BlockUseContext &) {
  const std::uint8_t nextInv =
      propertyValue(state, PropertyKind::Inverted) != 0 ? 0 : 1;
  const BlockState toggled = state.with(PropertyKind::Inverted, nextInv);
  world.setBlock(pos, toggled, 2);

  if (world.dimension().hasSkyLight) {
    const int sky = world.skyBrightness(pos).value_or(
        (world.canSeeSky(pos) ||
         (lightPropertiesOf(toggled).dampening == 0 &&
          world.canSeeSky(pos.relative(Direction::Up))))
            ? 15
            : 0);
    int target = std::max(0, sky - world.skyDarken);
    if (nextInv != 0) {
      target = 15 - target;
    } else if (target > 0) {
      const std::int64_t dayTicks = ((world.dayTime() % 24000) + 24000) % 24000;
      double sunAngle = (static_cast<double>(dayTicks) / 24000.0 - 0.25);
      sunAngle -= std::floor(sunAngle);
      double sunAngleRad = sunAngle * 2.0 * std::numbers::pi;
      const double offset = sunAngleRad < std::numbers::pi ? 0.0 : 2.0 * std::numbers::pi;
      sunAngleRad += (offset - sunAngleRad) * 0.2;
      target = static_cast<int>(
          std::lround(static_cast<double>(target) * std::cos(sunAngleRad)));
    }
    target = std::clamp(target, 0, 15);
    if (static_cast<int>(propertyValue(toggled, PropertyKind::Power)) != target) {
      world.setBlock(
          pos, toggled.with(PropertyKind::Power, static_cast<std::uint8_t>(target)),
          3);
    }
  }
  return true;
}

bool noteBlockUseWithoutItem(World &world, Pos pos, const BlockState &state,
                             const BlockUseContext &) {
  const std::uint8_t nextNote = static_cast<std::uint8_t>(
      (propertyValue(state, PropertyKind::Note, 0) + 1) % 25);
  world.setBlock(pos, state.with(PropertyKind::Note, nextNote), 3);
  if (world.getBlock(pos.relative(Direction::Up)).isAir())
    world.blockEvent(pos, state.name(), 0, 0);
  return true;
}

bool composterUseWithoutItem(World &world, Pos pos, const BlockState &state,
                             const BlockUseContext &) {
  if (propertyValue(state, PropertyKind::Level, 0) == 8) {
    world.setBlock(pos, state.with(PropertyKind::Level, std::uint8_t{0}), 3);
    world.spawnItemAt({pos.x + 0.5, pos.y + 1.01, pos.z + 0.5},
                      "minecraft:bone_meal", 1);
    return true;
  }
  return false;
}

// ---- canBeReplaced ----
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

// ---- getStateForPlacement ----
std::optional<BlockState>
redstoneTorchGetStateForPlacement(World &world, const Block &,
                                  const BlockPlaceContext &ctx) {
  for (Direction d : orderedPlacementDirections(ctx)) {
    if (d == Direction::Up)
      continue;
    if (d == Direction::Down) {
      if (redstoneTorchCanSurvive(world, ctx.targetPos))
        return Blocks::REDSTONE_TORCH.defaultState();
    } else {
      const Direction facing = opposite(d);
      if (redstoneWallTorchCanSurvive(world, ctx.targetPos, facing))
        return Blocks::REDSTONE_WALL_TORCH.defaultState().with(
            "facing", directionName(facing));
    }
  }
  return std::nullopt;
}

std::optional<BlockState>
faceAttachedGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  const BlockState base = block.defaultState();
  for (Direction d : orderedPlacementDirections(ctx)) {
    BlockState candidate;
    if (d == Direction::Up || d == Direction::Down) {
      candidate = base.with("face", d == Direction::Up ? "ceiling" : "floor")
                      .with("facing", directionName(ctx.horizontalFacing));
    } else {
      candidate =
          base.with("face", "wall").with("facing", directionName(opposite(d)));
    }
    if (leverCanAttach(world, ctx.targetPos, candidate))
      return candidate;
  }
  return std::nullopt;
}

std::optional<BlockState>
coralFanGetStateForPlacement(World &world, const Block &block,
                             const BlockPlaceContext &ctx) {
  const BlockState base = block.defaultState();
  const auto directions = orderedPlacementDirections(ctx);
  std::optional<BlockState> wall;
  for (Direction d : directions) {
    if (d != Direction::Up && d != Direction::Down) {
      wall = world.coralPlacementState(ctx.targetPos, base, opposite(d));
      if (wall)
        break;
    }
  }
  for (Direction d : directions) {
    if (d == Direction::Up)
      continue;
    auto candidate =
        d == Direction::Down
            ? world.coralPlacementState(ctx.targetPos, base, Direction::Up)
            : wall;
    if (candidate) {
      BlockState state = *candidate;
      if (state.hasProperty("waterlogged")) {
        const auto replacedFluid = fluidStateOf(world.getBlock(ctx.targetPos));
        const bool wet =
            fluidHasTag(replacedFluid.getType(), FluidTag::Water) &&
            replacedFluid.isFull();
        state = state.with(PropertyKind::Waterlogged,
                           wet ? std::uint8_t{1} : std::uint8_t{0});
      }
      return state;
    }
  }
  return std::nullopt;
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
  return applyStandardWaterlogging(
      world, ctx.targetPos,
      block.defaultState().with("type",
                                isTopHalfPlacement(ctx) ? "top" : "bottom"));
}

std::optional<BlockState>
stairsGetStateForPlacement(World &world, const Block &block,
                           const BlockPlaceContext &ctx) {
  BlockState state =
      block.defaultState()
          .with("facing", directionName(ctx.horizontalFacing))
          .with("half", isTopHalfPlacement(ctx) ? "top" : "bottom");
  state = world.updateFromNeighbourShapes(ctx.targetPos, state);
  return applyStandardWaterlogging(world, ctx.targetPos, state);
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
  return applyStandardWaterlogging(world, ctx.targetPos,
                                   block.defaultState().with("axis", axis));
}

std::optional<BlockState>
chestGetStateForPlacement(World &world, const Block &block,
                          const BlockPlaceContext &ctx) {
  BlockState state = chestPlacementState(world, ctx.targetPos,
                                         block.defaultState(),
                                         ctx.horizontalFacing, ctx.clickedFace,
                                         ctx.sneaking);
  return applyStandardWaterlogging(world, ctx.targetPos, state);
}

std::optional<BlockState>
railGetStateForPlacement(World &world, const Block &block,
                         const BlockPlaceContext &ctx) {
  const BlockState state = block.defaultState().with(
      "shape", (ctx.horizontalFacing == Direction::East ||
                ctx.horizontalFacing == Direction::West)
                   ? "east_west"
                   : "north_south");
  return applyStandardWaterlogging(world, ctx.targetPos, state);
}

std::optional<BlockState>
neighborShapeInitGetStateForPlacement(World &world, const Block &block,
                                      const BlockPlaceContext &ctx) {
  BlockState state =
      world.updateFromNeighbourShapes(ctx.targetPos, block.defaultState());
  return applyStandardWaterlogging(world, ctx.targetPos, state);
}

std::optional<BlockState>
genericFacingGetStateForPlacement(World &world, const Block &block,
                                  const BlockPlaceContext &ctx) {
  const Direction dir3d = lookingDirections(ctx.playerYaw, ctx.playerPitch)[0];
  const Direction candidate = opposite(dir3d);
  const Property *facingProp = block.stateDefinition().find("facing");
  std::uint32_t idx = 0;
  const Direction finalDir =
      (facingProp && facingProp->indexOf(directionName(candidate), idx))
          ? candidate
          : opposite(ctx.horizontalFacing);
  return applyStandardWaterlogging(
      world, ctx.targetPos,
      block.defaultState().with("facing", directionName(finalDir)));
}

// ---- canSurvive ----
bool pistonHeadBlockCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction d = directionOf(state);
  const BlockState base = world.getBlock(pos.relative(opposite(d)));
  return base.is(Blocks::PISTON) || base.is(Blocks::STICKY_PISTON) ||
         (base.is(Blocks::MOVING_PISTON) && facingOf(base) == facingOf(state));
}

// ---- playerWillDestroy ----
void pistonHeadPlayerWillDestroy(World &world, Pos pos, const BlockState &state,
                                 bool creative) {
  if (!creative)
    return;
  const Pos basePos = pos.relative(opposite(directionOf(state)));
  const BlockState base = world.getBlock(basePos);
  if ((pistonTypeOf(state) == PistonType::Sticky
           ? base.is(Blocks::STICKY_PISTON)
           : base.is(Blocks::PISTON)) &&
      extendedOf(base) && facingOf(base) == facingOf(state)) {
    world.setBlock(basePos, airState());
  }
}

// ---- isValidBonemealTarget / isBonemealSuccess ----
// 以下实现逐条对照 `BonemealableBlock` 的 26.1 实现类。槽位保持 nullptr 表示该方块
// 未实现 `BonemealableBlock`（等价于原版 `! instanceof BonemealableBlock`）。
//
// 仍留 TODO 的 `BonemealableBlock` 实现类（原因见 `docs/batch2-bonemeal-collision.md`）：
//   `GlowLichenBlock`  —— 需要完整 `MultifaceSpreader.canSpreadInAnyDirection`
//                        （`MultifaceSpreader.java` 的 `SpreadDirection` 状态机）；
//   `MossyCarpetBlock` —— 需要 `getUpdatedState` / `createTopperWithSideChance`
//                        这一整套 carpet 侧壁状态机（属 Batch 7「植物族」）；
//   `BonemealableFeaturePlacerBlock` / `GrassBlock` / `NyliumBlock` /
//   `MushroomBlock` / `NetherFungusBlock` —— `isValidBonemealTarget` 已精确实现，
//                        但 `performBonemeal` 需要在实时 `World` 上放置
//                        `ConfiguredFeature`，而这要先让 `ConfiguredFeature::place`
//                        接受 `FeatureBlockAccess&` 而不是 `WorldGenRegion&`。
//                        这些方块因此**只绑定 isValid / isSuccess**，不绑定
//                        `performBonemeal`，绝不静默成功。

// ---- 骨粉分支依赖的方块辅助 ----

// `BigDripleafBlock.canReplace`（`BigDripleafBlock.java:113-115`）：
// `air || WATER || SMALL_DRIPLEAF`。
bool bigDripleafCanReplace(const BlockState &oldState) {
  return oldState.isAir() || oldState.is(Blocks::WATER) ||
         oldState.is(Blocks::SMALL_DRIPLEAF);
}
// `BigDripleafBlock.canGrowInto`（`BigDripleafBlock.java:121-124`）。
bool bigDripleafCanGrowInto(const World &world, Pos pos) {
  return isInsideWorldY(world, pos.y) &&
         bigDripleafCanReplace(world.getBlock(pos));
}
// `BigDripleafBlock.canPlaceAt`（`BigDripleafBlock.java:117-119`）——原版就是直接
// 委托 `canGrowInto`。
bool bigDripleafCanPlaceAt(const World &world, Pos pos) {
  return bigDripleafCanGrowInto(world, pos);
}
// `BigDripleafStemBlock.place`（`BigDripleafStemBlock.java:67-70`）。
bool bigDripleafPlaceStem(World &world, Pos pos, const FluidState &fluidState,
                          Direction facing) {
  const BlockState newState =
      Blocks::BIG_DRIPLEAF_STEM.defaultState()
          .with("waterlogged", fluidState.getType().is(Fluids::water())
                                   ? "true"
                                   : "false")
          .with("facing", directionName(facing));
  return world.setBlock(pos, newState, 3);
}
// `BigDripleafBlock.place`（`BigDripleafBlock.java:126-129`）。
bool bigDripleafPlace(World &world, Pos pos, const FluidState &fluidState,
                      Direction facing) {
  const BlockState newState =
      Blocks::BIG_DRIPLEAF.defaultState()
          .with("waterlogged", fluidState.getType().is(Fluids::water())
                                   ? "true"
                                   : "false")
          .with("facing", directionName(facing));
  return world.setBlock(pos, newState, 3);
}
// `BigDripleafBlock.placeWithRandomHeight`（`BigDripleafBlock.java:92-111`）。
void bigDripleafPlaceWithRandomHeight(World &world, Random &random,
                                      Pos stemBottomPos, Direction facing) {
  // `Mth.nextInt(random, 2, 5)`
  const int desiredHeight = 2 + random.nextInt(4);
  Pos pos = stemBottomPos;
  int height = 0;
  while (height < desiredHeight && bigDripleafCanPlaceAt(world, pos)) {
    ++height;
    pos = pos.relative(Direction::Up);
  }
  const int leafY = stemBottomPos.y + height - 1;
  pos = stemBottomPos;
  while (pos.y < leafY) {
    bigDripleafPlaceStem(world, pos, fluidStateOf(world.getBlock(pos)), facing);
    pos = pos.relative(Direction::Up);
  }
  bigDripleafPlace(world, pos, fluidStateOf(world.getBlock(pos)), facing);
}

// ---- isValidBonemealTarget / isBonemealSuccess ----
// 以下实现逐条对照 `BonemealableBlock` 的 26.1 实现类。槽位保持 nullptr 表示该方块
// 未实现 `BonemealableBlock`（等价于原版 `! instanceof BonemealableBlock`）。

// `SeagrassBlock.isValidBonemealTarget`（`SeagrassBlock.java:76-79`）。
bool seagrassIsValidBonemealTarget(const World &world, Pos pos,
                                   const BlockState &) {
  return world.getBlock(pos.relative(Direction::Up)).is(Blocks::WATER);
}

// `SeaPickleBlock.isValidBonemealTarget`（`SeaPickleBlock.java:124-127`）。
bool seaPickleIsValidBonemealTarget(const World &world, Pos pos,
                                    const BlockState &state) {
  // `isDead(state)` = `!WATERLOGGED`（`SeaPickleBlock.java:60-62`）。
  if (state.getView("waterlogged") != "true")
    return false;
  return blockHasTag(world.getBlock(pos.relative(Direction::Down)),
                     "minecraft:coral_blocks")
      .value_or(false);
}

// `BigDripleafBlock.isValidBonemealTarget`（`BigDripleafBlock.java:172-175`）。
bool bigDripleafIsValidBonemealTarget(const World &world, Pos pos,
                                      const BlockState &) {
  const Pos above = pos.relative(Direction::Up);
  return bigDripleafCanGrowInto(world, above);
}


// `BigDripleafStemBlock.isValidBonemealTarget`（`BigDripleafStemBlock.java:101-105`）。
bool bigDripleafStemIsValidBonemealTarget(const World &world, Pos pos,
                                          const BlockState &) {
  const auto headPos = growingPlantHeadPos(
      world, pos, Blocks::BIG_DRIPLEAF_STEM, Blocks::BIG_DRIPLEAF,
      Direction::Up);
  if (!headPos)
    return false;
  return bigDripleafCanPlaceAt(world, headPos->relative(Direction::Up));
}

// `BigDripleafStemBlock.performBonemeal`（`BigDripleafStemBlock.java:112-122`）。
bool bigDripleafStemBonemeal(World &world, Pos pos, const BlockState &state) {
  const auto forwardPos = growingPlantHeadPos(
      world, pos, Blocks::BIG_DRIPLEAF_STEM, Blocks::BIG_DRIPLEAF,
      Direction::Up);
  if (!forwardPos)
    return false;
  const Pos headPos = *forwardPos;
  const Pos placeHeadPos = headPos.relative(Direction::Up);
  const Direction facing = directionOf(state);
  bigDripleafPlaceStem(world, headPos, fluidStateOf(world.getBlock(headPos)),
                       facing);
  bigDripleafPlace(world, placeHeadPos,
                   fluidStateOf(world.getBlock(placeHeadPos)), facing);
  return true;
}

// `SeagrassBlock.performBonemeal`（`SeagrassBlock.java:91-99`）：
// 把海草替换成一整株高海草（lower + upper）。
bool seagrassBonemeal(World &world, Pos pos, const BlockState &) {
  const Pos above = pos.relative(Direction::Up);
  world.setBlock(pos,
                 Blocks::TALL_SEAGRASS.defaultState().with("half", "lower"), 2);
  world.setBlock(above,
                 Blocks::TALL_SEAGRASS.defaultState().with("half", "upper"), 2);
  return true;
}

// `SeaPickleBlock.performBonemeal`（`SeaPickleBlock.java:134-170`）。
bool seaPickleBonemeal(World &world, Pos pos, const BlockState &state) {
  const int span = 5;
  int zSpan = 1;
  int count = 0;
  const int xStart = pos.x - 2;
  int zOffSet = 0;
  for (int x = 0; x < span; ++x) {
    for (int z = 0; z < zSpan; ++z) {
      const int endY = 2 + pos.y - 1;
      for (int startY = endY - 2; startY < endY; ++startY) {
        const Pos p{xStart + x, startY, pos.z - zOffSet + z};
        if (p != pos && world.random.nextInt(6) == 0 &&
            world.getBlock(p).is(Blocks::WATER)) {
          if (blockHasTag(world.getBlock(p.relative(Direction::Down)),
                          "minecraft:coral_blocks")
                  .value_or(false)) {
            world.setBlock(
                p, Blocks::SEA_PICKLE.defaultState().with(
                       "pickles", std::to_string(world.random.nextInt(4) + 1)),
                3);
          }
        }
      }
    }
    if (count < 2) {
      zSpan += 2;
      ++zOffSet;
    } else {
      zSpan -= 2;
      --zOffSet;
    }
    ++count;
  }
  world.setBlock(pos, state.with("pickles", "4"), 2);
  return true;
}

// `BigDripleafBlock.performBonemeal`（`BigDripleafBlock.java:182-191`）。
bool bigDripleafBonemeal(World &world, Pos pos, const BlockState &state) {
  const Pos abovePos = pos.relative(Direction::Up);
  if (!bigDripleafCanPlaceAt(world, abovePos))
    return false;
  const Direction facing = directionOf(state);
  bigDripleafPlaceStem(world, pos, fluidStateOf(world.getBlock(pos)), facing);
  bigDripleafPlace(world, abovePos, fluidStateOf(world.getBlock(abovePos)),
                   facing);
  return true;
}

// `SmallDripleafBlock.performBonemeal`（`SmallDripleafBlock.java:124-136`）。
bool smallDripleafBonemeal(World &world, Pos pos, const BlockState &state) {
  if (state.getView("half") == "lower") {
    const Pos above = pos.relative(Direction::Up);
    // `level.setBlock(above, level.getFluidState(above).createLegacyBlock(), 18)`
    const FluidState aboveFluid = fluidStateOf(world.getBlock(above));
    world.setBlock(above, aboveFluid.getType().createLegacyBlock(aboveFluid),
                   18);
    bigDripleafPlaceWithRandomHeight(world, world.random, pos,
                                     directionOf(state));
    return true;
  }
  const Pos below = pos.relative(Direction::Down);
  return smallDripleafBonemeal(world, below, world.getBlock(below));
}

} // namespace

namespace detail {
void bindInteractionBehaviours(Block &block) {
  auto &i = block.interactionBehaviours_;

  // useItemOn & useWithoutItem
  if (block.isFenceGate()) {
    i.useWithoutItem = &fenceGateUseWithoutItem;
  } else if (block.isDoor()) {
    i.useWithoutItem = &doorUseWithoutItem;
  } else if (block.isTrapdoor()) {
    i.useWithoutItem = &trapdoorUseWithoutItem;
  } else if (&block == &Blocks::DAYLIGHT_DETECTOR) {
    i.useWithoutItem = &daylightDetectorUseWithoutItem;
  } else if (&block == &Blocks::NOTE_BLOCK) {
    i.useWithoutItem = &noteBlockUseWithoutItem;
  } else if (&block == &Blocks::REDSTONE_WIRE) {
    i.useWithoutItem = &useWithoutItemWrap<redstoneWireUse, false>;
  } else if (&block == &Blocks::REPEATER) {
    i.useWithoutItem = &useWithoutItemWrap<repeaterUse>;
  } else if (&block == &Blocks::COMPARATOR) {
    i.useWithoutItem = &useWithoutItemWrap<comparatorUse>;
  } else if (&block == &Blocks::LEVER) {
    i.useWithoutItem = &useWithoutItemWrap<leverUse>;
  } else if (block.isButton()) {
    i.useWithoutItem = &useWithoutItemWrap<buttonUse>;
  } else if (&block == &Blocks::COMPOSTER) {
    i.useItemOn = &composterUseItemOn;
    i.useWithoutItem = &composterUseWithoutItem;
  } else if (block.isChest() || &block == &Blocks::BARREL ||
             &block == &Blocks::DISPENSER || &block == &Blocks::DROPPER ||
             &block == &Blocks::HOPPER || &block == &Blocks::BREWING_STAND ||
             &block == &Blocks::FURNACE || &block == &Blocks::BLAST_FURNACE ||
             &block == &Blocks::SMOKER) {
    i.useWithoutItem = [](World &, Pos p, const BlockState &s,
                          const BlockUseContext &ctx) {
      if (ctx.openContainer)
        ctx.openContainer(ctx.userData, p, s);
      return true;
    };
  } else if (block.isShulkerBox()) {
    i.useWithoutItem = [](World &w, Pos p, const BlockState &s,
                          const BlockUseContext &ctx) {
      if (shulkerBoxCanOpen(w, p, s) && ctx.openContainer)
        ctx.openContainer(ctx.userData, p, s);
      return true;
    };
  } else if (&block == &Blocks::ENCHANTING_TABLE ||
             &block == &Blocks::CRAFTING_TABLE) {
    i.useWithoutItem = [](World &, Pos p, const BlockState &s,
                          const BlockUseContext &ctx) {
      if (ctx.openContainer)
        ctx.openContainer(ctx.userData, p, s);
      return true;
    };
  } else if (block.isBed()) {
    i.useWithoutItem = [](World &, Pos p, const BlockState &,
                          const BlockUseContext &ctx) {
      if (ctx.sleepInBed)
        ctx.sleepInBed(ctx.userData, p);
      return true;
    };
  }

  // canBeReplaced
  if (&block == &Blocks::SNOW) {
    i.canBeReplaced = [](const BlockState &s, const BlockPlaceContext &) {
      return propertyValue(s, PropertyKind::Layers, 1) == 1;
    };
  } else if (block.isSlab()) {
    i.canBeReplaced = &slabCanBeReplaced;
  }

  // getStateForPlacement
  if (&block == &Blocks::REDSTONE_WIRE) {
    i.getStateForPlacement = [](World &w, const Block &,
                                const BlockPlaceContext &ctx)
        -> std::optional<BlockState> {
      return redstoneWirePlacementState(w, ctx.targetPos);
    };
  } else if (&block == &Blocks::REDSTONE_TORCH) {
    i.getStateForPlacement = &redstoneTorchGetStateForPlacement;
  } else if (&block == &Blocks::LEVER || block.isButton()) {
    i.getStateForPlacement = &faceAttachedGetStateForPlacement;
  } else if (&block == &Blocks::REPEATER) {
    i.getStateForPlacement = [](World &w, const Block &,
                                const BlockPlaceContext &ctx)
        -> std::optional<BlockState> {
      return repeaterPlacementState(w, ctx.targetPos, ctx.horizontalFacing);
    };
  } else if (&block == &Blocks::COMPARATOR) {
    i.getStateForPlacement = [](World &, const Block &,
                                const BlockPlaceContext &ctx)
        -> std::optional<BlockState> {
      return comparatorPlacementState(ctx.horizontalFacing);
    };
  } else if ((block.isCoralFan() || block.isCoralWallFan()) &&
             block.supported()) {
    i.getStateForPlacement = &coralFanGetStateForPlacement;
  } else if (block.isSlab()) {
    i.getStateForPlacement = &slabGetStateForPlacement;
  } else if (block.isStairs()) {
    i.getStateForPlacement = &stairsGetStateForPlacement;
  } else if (block.isFenceGate()) {
    i.getStateForPlacement = &fenceGateGetStateForPlacement;
  } else if (block.isRotatedPillar()) {
    i.getStateForPlacement = &rotatedPillarGetStateForPlacement;
  } else if (block.isChest()) {
    i.getStateForPlacement = &chestGetStateForPlacement;
  } else if (&block == &Blocks::BARREL || &block == &Blocks::DISPENSER ||
             &block == &Blocks::DROPPER) {
    i.getStateForPlacement = [](World &, const Block &b,
                                const BlockPlaceContext &ctx)
        -> std::optional<BlockState> {
      return barrelPlacementState(
          b.defaultState(), lookingDirections(ctx.playerYaw, ctx.playerPitch)[0]);
    };
  } else if (&block == &Blocks::HOPPER) {
    i.getStateForPlacement = [](World &w, const Block &b,
                                const BlockPlaceContext &ctx)
        -> std::optional<BlockState> {
      return hopperPlacementState(w, ctx.targetPos, b.defaultState(),
                                  ctx.clickedFace);
    };
  } else if (&block == &Blocks::OBSERVER) {
    i.getStateForPlacement = [](World &, const Block &b,
                                const BlockPlaceContext &ctx)
        -> std::optional<BlockState> {
      return b.defaultState().with(
          "facing",
          directionName(lookingDirections(ctx.playerYaw, ctx.playerPitch)[0]));
    };
  } else if (block.isLeaves()) {
    // `LeavesBlock.getStateForPlacement`（`LeavesBlock.java:161-166`）。
    i.getStateForPlacement = [](World &w, const Block &b,
                                const BlockPlaceContext &ctx)
        -> std::optional<BlockState> {
      return leavesPlacementState(b.defaultState(), w, ctx.targetPos);
    };
  } else if (block.isRail()) {
    i.getStateForPlacement = &railGetStateForPlacement;
  } else if (&block == &Blocks::REDSTONE_LAMP) {
    i.getStateForPlacement = [](World &w, const Block &b,
                                const BlockPlaceContext &ctx)
        -> std::optional<BlockState> {
      return b.defaultState().with(
          PropertyKind::Lit,
          w.hasNeighborSignal(ctx.targetPos) ? std::uint8_t{1}
                                             : std::uint8_t{0});
    };
  } else if (block.isWall() || block.isFence() || block.isIronBars() ||
             &block == &Blocks::GRASS_BLOCK || &block == &Blocks::MYCELIUM ||
             &block == &Blocks::PODZOL || &block == &Blocks::NOTE_BLOCK) {
    i.getStateForPlacement = &neighborShapeInitGetStateForPlacement;
  } else if (block.stateDefinition().find("facing") != nullptr) {
    i.getStateForPlacement = &genericFacingGetStateForPlacement;
  }

  // canSurvive
  if (&block == &Blocks::REDSTONE_WIRE) {
    i.canSurvive = &canSurvivePos<redstoneWireCanSurvive>;
  } else if (&block == &Blocks::REDSTONE_TORCH) {
    i.canSurvive = &canSurvivePos<redstoneTorchCanSurvive>;
  } else if (&block == &Blocks::REDSTONE_WALL_TORCH) {
    i.canSurvive = [](World &w, Pos p, const BlockState &s) {
      return redstoneWallTorchCanSurvive(w, p, directionOf(s));
    };
  } else if (&block == &Blocks::LEVER || block.isButton()) {
    i.canSurvive = &leverCanAttach;
  } else if (&block == &Blocks::REPEATER || &block == &Blocks::COMPARATOR) {
    i.canSurvive = &canSurvivePos<diodeCanSurvive>;
  } else if (block.isPressurePlate()) {
    i.canSurvive = &canSurvivePos<pressurePlateCanSurvive>;
  } else if (block.isCarpet()) {
    i.canSurvive = [](World &w, Pos p, const BlockState &) {
      return !w.getBlock(p.relative(Direction::Down)).isAir();
    };
  } else if ((block.isCoralFan() || block.isCoralWallFan()) &&
             block.supported()) {
    i.canSurvive = &coralCanSurvive;
  } else if (&block == &Blocks::PISTON_HEAD) {
    i.canSurvive = &pistonHeadBlockCanSurvive;
  } else if (block.isRail()) {
    i.canSurvive = &railCanSurvive;
  }

  // setPlacedBy
  if (&block == &Blocks::REPEATER || &block == &Blocks::COMPARATOR) {
    i.setPlacedBy = &diodeSetPlacedBy;
  }

  // playerWillDestroy
  if (&block == &Blocks::PISTON_HEAD) {
    i.playerWillDestroy = &pistonHeadPlayerWillDestroy;
  }

  // isValidBonemealTarget / isBonemealSuccess / performBonemeal
  //
  // 原版 `BonemealableBlock` 是一个接口，三个方法必须一起实现，因此每个分支都同时
  // 给出三个槽位。`isValidBonemealTarget` 缺失会让骨粉完全无效——这正是
  // `BoneMealItem.growCrop`（`BoneMealItem.java:66-81`）的语义。
  if (&block == &Blocks::SEAGRASS) {
    i.isValidBonemealTarget = &seagrassIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &seagrassBonemeal;
  } else if (&block == &Blocks::SEA_PICKLE) {
    i.isValidBonemealTarget = &seaPickleIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &seaPickleBonemeal;
  } else if (&block == &Blocks::BIG_DRIPLEAF) {
    i.isValidBonemealTarget = &bigDripleafIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &bigDripleafBonemeal;
  } else if (&block == &Blocks::BIG_DRIPLEAF_STEM) {
    i.isValidBonemealTarget = &bigDripleafStemIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &bigDripleafStemBonemeal;
  } else if (&block == &Blocks::SMALL_DRIPLEAF) {
    i.isValidBonemealTarget = &alwaysValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &smallDripleafBonemeal;
  }
  detail::bindCropAndStemInteractions(block, i);
  detail::bindPlantAndFloraInteractions(block, i);
  detail::bindGrowingPlantInteractions(block, i);
  // TODO(Batch 7)：`PALE_MOSS_CARPET`（`MossyCarpetBlock`）的
  // `createTopperWithSideChance` 侧壁状态机尚未建模，因此不绑定骨粉槽位。
  // TODO(Batch 7)：`GLOW_LICHEN`（`GlowLichenBlock`）的
  // `MultifaceSpreader.canSpreadInAnyDirection` 尚未建模。

  // Batch 5：13 种「存储型」方块实体所在方块的 useItemOn / useWithoutItem。
  // 放在最后，保证它只填补上面 if/else 链没有覆盖到的方块——既有 13 种 BE 与
  // 其它已绑定交互的方块一个字节都不受影响。
  detail::bindStorageBlockInteractions(block);
}
} // namespace detail

bool Block::useItemOn(World &world, Pos pos, const BlockState &state,
                      const BlockUseContext &ctx) const {
  return interactionBehaviours_.useItemOn &&
         interactionBehaviours_.useItemOn(world, pos, state, ctx);
}

bool Block::useWithoutItem(World &world, Pos pos, const BlockState &state,
                           const BlockUseContext &ctx) const {
  return interactionBehaviours_.useWithoutItem &&
         interactionBehaviours_.useWithoutItem(world, pos, state, ctx);
}

bool Block::canBeReplaced(const BlockState &state,
                          const BlockPlaceContext &ctx) const {
  if (interactionBehaviours_.canBeReplaced)
    return interactionBehaviours_.canBeReplaced(state, ctx);
  return state.isAir() || state.block().isLiquid() ||
         state.block().metadata().replaceable;
}

std::optional<BlockState>
Block::getStateForPlacement(World &world, const BlockPlaceContext &ctx) const {
  if (interactionBehaviours_.getStateForPlacement)
    return interactionBehaviours_.getStateForPlacement(world, *this, ctx);
  return applyStandardWaterlogging(world, ctx.targetPos, defaultState());
}

bool Block::canSurvive(World &world, Pos pos, const BlockState &state) const {
  if (interactionBehaviours_.canSurvive)
    return interactionBehaviours_.canSurvive(world, pos, state);
  return true;
}

void Block::setPlacedBy(World &world, Pos pos, const BlockState &state) const {
  if (interactionBehaviours_.setPlacedBy)
    interactionBehaviours_.setPlacedBy(world, pos, state);
}

void Block::playerWillDestroy(World &world, Pos pos, const BlockState &state,
                              bool creative) const {
  if (interactionBehaviours_.playerWillDestroy)
    interactionBehaviours_.playerWillDestroy(world, pos, state, creative);
}

bool Block::isValidBonemealTarget(const World &world, Pos pos,
                                   const BlockState &state) const {
  return interactionBehaviours_.isValidBonemealTarget &&
         interactionBehaviours_.isValidBonemealTarget(world, pos, state);
}

bool Block::isBonemealSuccess(World &world, Random &random, Pos pos,
                              const BlockState &state) const {
  return interactionBehaviours_.isBonemealSuccess &&
         interactionBehaviours_.isBonemealSuccess(world, random, pos, state);
}

bool Block::performBonemeal(World &world, Pos pos,
                            const BlockState &state) const {
  return interactionBehaviours_.performBonemeal &&
         interactionBehaviours_.performBonemeal(world, pos, state);
}

} // namespace redstone
