#include "redstone/world/block/block.hpp"
#include "redstone/core/shapes.hpp"
#include "redstone/world/block/entity/containers.hpp"
#include "redstone/world/block/rail.hpp"
#include "redstone/world/block/redstone.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/fluid/fluid_flow.hpp"
#include "redstone/world/level/world.hpp"
#include "redstone/world/block/bonemeal.hpp"
#include "redstone/world/block/block_leaves.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_stack.hpp"
#include "redstone/world/levelgen/feature.hpp"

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

bool isInsideWorldY(const World &world, int y) noexcept {
  return y >= world.minY() && y < world.maxY();
}

int parseIntProp(const BlockState &state, std::string_view key, int fallback) {
  int val = 0;
  const std::string_view view = state.getView(key);
  if (view.empty())
    return fallback;
  for (char c : view) {
    if (c < '0' || c > '9')
      return fallback;
    val = val * 10 + (c - '0');
  }
  return val;
}

BlockState applyStandardWaterlogging(const World &world, Pos target,
                                     BlockState state) {
  if (state.block().isWaterloggedHost()) {
    const bool wet = fluidStateOf(world.getBlock(target)).is(Fluids::water());
    state = state.with(PropertyKind::Waterlogged,
                       wet ? std::uint8_t{1} : std::uint8_t{0});
  }
  return state;
}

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

// ---- performBonemeal ----
template <int MaxAge>
bool cropBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = parseIntProp(state, "age", -1);
  if (age < 0 || age >= MaxAge)
    return false;
  const int bonus =
      MaxAge == 7 ? (2 + world.random.nextInt(4)) : 1; // Mth.nextInt(rng, 2, 5)
  const int nextAge = std::min(MaxAge, age + bonus);
  world.setBlock(pos, state.with("age", std::to_string(nextAge)), 3);
  return true;
}

// 对应 `SaplingBlock.isValidBonemealTarget`（`SaplingBlock.java:59-67`）。
bool saplingIsValidBonemealTarget(const World &world, Pos pos,
                                  const BlockState &state) {
  const int minHeight =
      worldgen::saplingTreeMinimumHeight(world, state).value_or(0);
  return isInsideWorldY(world, pos.y + minHeight);
}

// 对应 `SaplingBlock.isBonemealSuccess`（`SaplingBlock.java:69-73`）：
// `level.getRandom().nextFloat() < 0.45`。原版读的是 **Level 的随机源**。
bool saplingIsBonemealSuccess(World &world, Random &, Pos, const BlockState &) {
  return world.random.nextFloat() < 0.45f;
}

// 对应 `SaplingBlock.performBonemeal` -> `advanceTree`（`SaplingBlock.java:125-134`）。
// 这里**不再**包含 0.45 随机门：它已移到 `saplingIsBonemealSuccess`。
bool saplingBonemeal(World &world, Pos pos, const BlockState &state) {
  if (state.getView("stage") == "0") {
    world.setBlock(pos, state.with("stage", "1"), 260);
  } else {
    (void)worldgen::growSaplingTreeInWorld(world, pos, state, world.random);
  }
  return true;
}

bool mangrovePropaguleBonemeal(World &world, Pos pos, const BlockState &state) {
  if (state.getView("hanging") == "true") {
    const int age = parseIntProp(state, "age", 4);
    if (age >= 4)
      return false;
    world.setBlock(pos, state.with("age", std::to_string(age + 1)), 2);
    return true;
  }
  return saplingBonemeal(world, pos, state);
}

// 对应 `AzaleaBlock.isValidBonemealTarget`（`AzaleaBlock.java:42-50`）。
bool azaleaIsValidBonemealTarget(const World &world, Pos pos,
                                 const BlockState &state) {
  const int minHeight =
      worldgen::saplingTreeMinimumHeight(world, state).value_or(0);
  return isInsideWorldY(world, pos.y + minHeight + 2) &&
         fluidStateOf(world.getBlock(pos.relative(Direction::Up))).isEmpty();
}

// 对应 `AzaleaBlock.isBonemealSuccess`（`AzaleaBlock.java:52-55`）。
bool azaleaIsBonemealSuccess(World &world, Random &, Pos, const BlockState &) {
  return world.random.nextFloat() < 0.45f;
}

// 对应 `AzaleaBlock.performBonemeal`（`AzaleaBlock.java:57-60`）：无条件生长。
bool azaleaBonemeal(World &world, Pos pos, const BlockState &state) {
  (void)worldgen::growSaplingTreeInWorld(world, pos, state, world.random);
  return true;
}

bool tryBoneMealGrowingPlant(World &world, Pos pos, const BlockState &state,
                             const Block &headBlock, const Block &bodyBlock,
                             Direction growthDir, bool inWater,
                             bool netherVines) {
  Pos headPos = pos;
  if (state.is(bodyBlock)) {
    while (true) {
      const Pos nextPos = headPos.relative(growthDir);
      if (!isInsideWorldY(world, nextPos.y))
        return false;
      const BlockState nextState = world.getBlock(nextPos);
      if (nextState.is(headBlock)) {
        headPos = nextPos;
        break;
      }
      if (!nextState.is(bodyBlock))
        return false;
      headPos = nextPos;
    }
  }
  const BlockState headState = world.getBlock(headPos);
  if (!headState.is(headBlock))
    return false;
  auto canGrowInto = [&](const BlockState &s) {
    return inWater ? s.is(Blocks::WATER) : s.isAir();
  };
  Pos forwardPos = headPos.relative(growthDir);
  if (!isInsideWorldY(world, forwardPos.y) ||
      !canGrowInto(world.getBlock(forwardPos))) {
    return false;
  }
  int blocksToGrow = 1;
  if (netherVines) {
    double prob = 1.0;
    blocksToGrow = 0;
    while (world.random.nextDouble() < prob) {
      ++blocksToGrow;
      prob *= 0.826;
    }
  }
  int nextAge = std::min(parseIntProp(headState, "age", 0) + 1, 25);
  Pos prevHeadPos = headPos;
  bool grewAny = false;
  for (int i = 0; i < blocksToGrow && isInsideWorldY(world, forwardPos.y) &&
                  canGrowInto(world.getBlock(forwardPos));
       ++i) {
    world.setBlock(prevHeadPos, bodyBlock.defaultState(), 3);
    world.setBlock(forwardPos, headState.with("age", std::to_string(nextAge)),
                   3);
    prevHeadPos = forwardPos;
    forwardPos = forwardPos.relative(growthDir);
    nextAge = std::min(nextAge + 1, 25);
    grewAny = true;
  }
  return grewAny || blocksToGrow == 0;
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

// `CropBlock.isValidBonemealTarget`（`CropBlock.java:173-176`）：`!isMaxAge(state)`。
template <int MaxAge>
bool cropIsValidBonemealTarget(const World &, Pos, const BlockState &state) {
  const int age = parseIntProp(state, "age", -1);
  return age >= 0 && age < MaxAge;
}
// `CropBlock.isBonemealSuccess`（`CropBlock.java:178-181`）：恒 true。
bool alwaysBonemealSuccess(World &, Random &, Pos, const BlockState &) {
  return true;
}
// 恒 true 的 `isValidBonemealTarget`：`TallFlowerBlock`（`TallFlowerBlock.java:25-28`）、
// `FlowerBedBlock`（`FlowerBedBlock.java:84-87`）、
// `SmallDripleafBlock`（`SmallDripleafBlock.java:114-117`）。
bool alwaysValidBonemealTarget(const World &, Pos, const BlockState &) {
  return true;
}

// `StemBlock.isValidBonemealTarget`（`StemBlock.java:114-117`）：`AGE != 7`。
bool stemIsValidBonemealTarget(const World &, Pos, const BlockState &state) {
  return parseIntProp(state, "age", -1) != 7;
}

// `SweetBerryBushBlock.isValidBonemealTarget`（`SweetBerryBushBlock.java:147-150`）。
bool sweetBerryBushIsValidBonemealTarget(const World &world, Pos pos,
                                         const BlockState &state) {
  const int age = parseIntProp(state, "age", -1);
  return age >= 0 && age < 3 &&
         world.getBlock(pos.relative(Direction::Up)).isAir() &&
         isInsideWorldY(world, pos.y + 1);
}

// `CocoaBlock.isValidBonemealTarget`（`CocoaBlock.java:107-110`）：`AGE < 2`。
bool cocoaIsValidBonemealTarget(const World &, Pos, const BlockState &state) {
  const int age = parseIntProp(state, "age", -1);
  return age >= 0 && age < 2;
}

// `BambooSaplingBlock.isValidBonemealTarget`（`BambooSaplingBlock.java:76-79`）。
bool bambooSaplingIsValidBonemealTarget(const World &world, Pos pos,
                                        const BlockState &) {
  return world.getBlock(pos.relative(Direction::Up)).isAir() &&
         isInsideWorldY(world, pos.y + 1);
}

// `BambooStalkBlock.getHeightAboveUpToMax` / `getHeightBelowUpToMax`
//（`BambooStalkBlock.java:196-215`）：向上/下最多数 16 格同类竹子。
int bambooHeightAboveUpToMax(const World &world, Pos pos) {
  int height = 0;
  while (height < 16 &&
         world.getBlock(pos.relative(Direction::Up)).is(Blocks::BAMBOO)) {
    ++height;
    pos = pos.relative(Direction::Up);
  }
  return height;
}
int bambooHeightBelowUpToMax(const World &world, Pos pos) {
  int height = 0;
  while (height < 16 &&
         world.getBlock(pos.relative(Direction::Down)).is(Blocks::BAMBOO)) {
    ++height;
    pos = pos.relative(Direction::Down);
  }
  return height;
}
// `BambooStalkBlock.isValidBonemealTarget`（`BambooStalkBlock.java:157-166`）。
bool bambooStalkIsValidBonemealTarget(const World &world, Pos pos,
                                      const BlockState &) {
  const int heightAbove = bambooHeightAboveUpToMax(world, pos);
  const int heightBelow = bambooHeightBelowUpToMax(world, pos);
  const Pos topPos{pos.x, pos.y + heightAbove, pos.z};
  const Pos growthPos{pos.x, pos.y + heightAbove + 1, pos.z};
  return heightAbove + heightBelow + 1 < 16 &&
         world.getBlock(topPos).getView("stage") != "1" &&
         isInsideWorldY(world, growthPos.y) &&
         world.getBlock(growthPos).isAir();
}

// `GrowingPlantHeadBlock.isValidBonemealTarget`（`GrowingPlantHeadBlock.java:113-117`）。
bool growingPlantHeadIsValidBonemealTarget(const World &world, Pos pos,
                                           Direction growthDir, bool inWater) {
  const Pos growthPos = pos.relative(growthDir);
  const BlockState target = world.getBlock(growthPos);
  const bool canGrowInto = inWater ? target.is(Blocks::WATER) : target.isAir();
  return canGrowInto && isInsideWorldY(world, growthPos.y);
}

// `GrowingPlantBodyBlock.getHeadPos`（`GrowingPlantBodyBlock.java:92-94`）：
// `BlockUtil.getTopConnectedBlock`，沿 `growthDir` 找 `headBlock`。
std::optional<Pos> growingPlantHeadPos(const World &world, Pos pos,
                                       const Block &bodyBlock,
                                       const Block &headBlock,
                                       Direction growthDir) {
  Pos cur = pos;
  for (int i = 0; i < 384; ++i) {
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

// `TallGrassBlock.isValidBonemealTarget`（`TallGrassBlock.java:33-36`）。
bool tallGrassIsValidBonemealTarget(const World &world, Pos pos,
                                    const BlockState &state) {
  const BlockState grown = state.is(Blocks::FERN)
                               ? Blocks::LARGE_FERN.defaultState()
                               : Blocks::TALL_GRASS.defaultState();
  // `canSurvive` 在本引擎里是非 const 成员（需要 `World&` 读取邻居）。
  // 原版对应的是只读 `LevelReader`；这里的 `const_cast` 不会让被调方写入世界。
  return grown.block().canSurvive(const_cast<World &>(world), pos, grown) &&
         world.getBlock(pos.relative(Direction::Up)).isAir() &&
         isInsideWorldY(world, pos.y + 1);
}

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

// `RootedDirtBlock.isValidBonemealTarget`（`RootedDirtBlock.java:24-27`）。
bool rootedDirtIsValidBonemealTarget(const World &world, Pos pos,
                                     const BlockState &) {
  return world.getBlock(pos.relative(Direction::Down)).isAir() &&
         isInsideWorldY(world, pos.y - 1);
}

// `HangingMossBlock.getTip`（`HangingMossBlock.java:110-120`）。
Pos hangingMossTip(const World &world, Pos pos) {
  Pos cur = pos;
  for (int i = 0; i < 384; ++i) {
    const Pos next = cur.relative(Direction::Down);
    if (!isInsideWorldY(world, next.y))
      return cur;
    if (!world.getBlock(next).is(Blocks::PALE_HANGING_MOSS))
      return cur;
    cur = next;
  }
  return cur;
}
// `HangingMossBlock.isValidBonemealTarget`（`HangingMossBlock.java:100-104`）。
bool hangingMossIsValidBonemealTarget(const World &world, Pos pos,
                                      const BlockState &) {
  const Pos growPos = hangingMossTip(world, pos).relative(Direction::Down);
  return world.getBlock(growPos).isAir() && isInsideWorldY(world, growPos.y);
}

// `BushBlock.isValidBonemealTarget`（`BushBlock.java:33-36`）与
// `FireflyBushBlock.isValidBonemealTarget`（`FireflyBushBlock.java:50-53`）：
// `BonemealableBlock.hasSpreadableNeighbourPos`。
bool bushSpreadIsValidBonemealTarget(const World &world, Pos pos,
                                     const BlockState &state) {
  return hasSpreadableNeighbourPos(world, pos, state);
}

// `ShortDryGrassBlock.isValidBonemealTarget`（`ShortDryGrassBlock.java:39-42`）。
bool shortDryGrassIsValidBonemealTarget(const World &world, Pos pos,
                                        const BlockState &) {
  return world.getBlock(pos.relative(Direction::Up)).isAir() &&
         isInsideWorldY(world, pos.y + 1);
}

// `TallDryGrassBlock.isValidBonemealTarget`（`TallDryGrassBlock.java:39-44`）。
bool tallDryGrassIsValidBonemealTarget(const World &world, Pos pos,
                                       const BlockState &) {
  return hasSpreadableNeighbourPos(world, pos,
                                   Blocks::SHORT_DRY_GRASS.defaultState()) &&
         world.getBlock(pos.relative(Direction::Up)).isAir() &&
         isInsideWorldY(world, pos.y + 1);
}

// `MushroomBlock.isValidBonemealTarget`（`MushroomBlock.java:103-124`）：
// 需解析到 `AbstractHugeMushroomFeature` 且 `foliage_radius` 已知，
// 判定 `isInsideBuildHeight(pos.above(4 + foliageRadius))`。
// 26.1 导出配置：`huge_red_mushroom.json` foliage_radius=2、
// `huge_brown_mushroom.json` foliage_radius=3。
bool mushroomIsValidBonemealTarget(const World &world, Pos pos,
                                   const BlockState &state) {
  const int foliageRadius = state.is(Blocks::RED_MUSHROOM) ? 2 : 3;
  return isInsideWorldY(world, pos.y + 4 + foliageRadius);
}

// `NetherFungusBlock.isValidBonemealTarget`（`NetherFungusBlock.java:67-71`）。
bool netherFungusIsValidBonemealTarget(const World &world, Pos pos,
                                       const BlockState &state) {
  const Block &required = state.is(Blocks::CRIMSON_FUNGUS)
                              ? Blocks::CRIMSON_NYLIUM
                              : Blocks::WARPED_NYLIUM;
  return world.getBlock(pos.relative(Direction::Down)).is(required) &&
         isInsideWorldY(world, pos.y + 1);
}

// `NetherFungusBlock.isBonemealSuccess`（`NetherFungusBlock.java:73-76`）。
bool netherFungusIsBonemealSuccess(World &world, Random &, Pos,
                                   const BlockState &) {
  return world.random.nextFloat() < 0.4f;
}

// `BigDripleafBlock.isValidBonemealTarget`（`BigDripleafBlock.java:172-175`）。
bool bigDripleafIsValidBonemealTarget(const World &world, Pos pos,
                                      const BlockState &) {
  const Pos above = pos.relative(Direction::Up);
  return bigDripleafCanGrowInto(world, above);
}


// `NyliumBlock.isValidBonemealTarget`（`NyliumBlock.java:47-50`）与
// `GrassBlock.isValidBonemealTarget`（`GrassBlock.java:34-37`）同构。
bool aboveAirAndInsideBuildHeight(const World &world, Pos pos,
                                  const BlockState &) {
  const Pos above = pos.relative(Direction::Up);
  return world.getBlock(above).isAir() && isInsideWorldY(world, above.y);
}

// `NetherrackBlock.isValidBonemealTarget`（`NetherrackBlock.java:26-39`）。
bool netherrackIsValidBonemealTarget(const World &world, Pos pos,
                                     const BlockState &) {
  if (!lightPropertiesOf(world.getBlock(pos.relative(Direction::Up)))
           .propagatesSkylightDown) {
    return false;
  }
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        if (blockHasTag(world.getBlock({pos.x + dx, pos.y + dy, pos.z + dz}),
                        "minecraft:nylium")
                .value_or(false)) {
          return true;
        }
      }
    }
  }
  return false;
}

// `BonemealableFeaturePlacerBlock.isValidBonemealTarget`
//（`BonemealableFeaturePlacerBlock.java:34-37`）：`above().isAir()`。
bool featurePlacerIsValidBonemealTarget(const World &world, Pos pos,
                                        const BlockState &) {
  return world.getBlock(pos.relative(Direction::Up)).isAir();
}


// ---- GrowingPlant / CaveVines / 其余骨粉辅助 ----

// `GrowingPlantHeadBlock.isValidBonemealTarget` 与
// `GrowingPlantBodyBlock.isValidBonemealTarget` 的统一入口。
// 26.1 里 `KelpBlock` / `WeepingVinesBlock` / `TwistingVinesBlock` 继承
// `GrowingPlantHeadBlock`，`*PlantBlock` 继承 `GrowingPlantBodyBlock`：
//   kelp           -> 向上，长进 `WATER`
//   weeping_vines  -> 向下，长进 `AIR`
//   twisting_vines -> 向上，长进 `AIR`
bool kelpIsValidBonemealTarget(const World &world, Pos pos,
                               const BlockState &state) {
  if (state.is(Blocks::KELP))
    return growingPlantHeadIsValidBonemealTarget(world, pos, Direction::Up,
                                                 true);
  const auto headPos = growingPlantHeadPos(
      world, pos, Blocks::KELP_PLANT, Blocks::KELP, Direction::Up);
  return headPos && growingPlantHeadIsValidBonemealTarget(world, *headPos,
                                                          Direction::Up, true);
}
bool weepingVinesIsValidBonemealTarget(const World &world, Pos pos,
                                       const BlockState &state) {
  if (state.is(Blocks::WEEPING_VINES))
    return growingPlantHeadIsValidBonemealTarget(world, pos, Direction::Down,
                                                 false);
  const auto headPos = growingPlantHeadPos(
      world, pos, Blocks::WEEPING_VINES_PLANT, Blocks::WEEPING_VINES,
      Direction::Down);
  return headPos && growingPlantHeadIsValidBonemealTarget(world, *headPos,
                                                          Direction::Down,
                                                          false);
}
bool twistingVinesIsValidBonemealTarget(const World &world, Pos pos,
                                        const BlockState &state) {
  if (state.is(Blocks::TWISTING_VINES))
    return growingPlantHeadIsValidBonemealTarget(world, pos, Direction::Up,
                                                 false);
  const auto headPos = growingPlantHeadPos(
      world, pos, Blocks::TWISTING_VINES_PLANT, Blocks::TWISTING_VINES,
      Direction::Up);
  return headPos && growingPlantHeadIsValidBonemealTarget(world, *headPos,
                                                          Direction::Up, false);
}

// `CaveVinesBlock` / `CaveVinesPlantBlock`：26.1 覆写
// `isValidBonemealTarget` 为 `!BERRIES`。
bool caveVinesIsValidBonemealTarget(const World &, Pos,
                                    const BlockState &state) {
  return state.getView("berries") != "true";
}
bool caveVinesBonemeal(World &world, Pos pos, const BlockState &state) {
  if (state.getView("berries") == "true")
    return false;
  world.setBlock(pos, state.with("berries", "true"), 2);
  return true;
}

// `KelpBlock` / `KelpPlantBlock` 的 `performBonemeal` 共用
// `tryBoneMealGrowingPlant`（本文件上文已实现，等价于
// `GrowingPlantHeadBlock.performBonemeal` 与 `GrowingPlantBodyBlock` 的委托）。
bool kelpBonemeal(World &world, Pos pos, const BlockState &state) {
  return tryBoneMealGrowingPlant(world, pos, state, Blocks::KELP,
                                 Blocks::KELP_PLANT, Direction::Up, true, false);
}
bool weepingVinesBonemeal(World &world, Pos pos, const BlockState &state) {
  return tryBoneMealGrowingPlant(world, pos, state, Blocks::WEEPING_VINES,
                                 Blocks::WEEPING_VINES_PLANT, Direction::Down,
                                 false, true);
}
bool twistingVinesBonemeal(World &world, Pos pos, const BlockState &state) {
  return tryBoneMealGrowingPlant(world, pos, state, Blocks::TWISTING_VINES,
                                 Blocks::TWISTING_VINES_PLANT, Direction::Up,
                                 false, true);
}

// `MushroomBlock.isBonemealSuccess`（`MushroomBlock.java:126-129`）：
// `random.nextFloat() < 0.4`。
bool mushroomIsBonemealSuccess(World &world, Random &, Pos,
                               const BlockState &) {
  return world.random.nextFloat() < 0.4f;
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

// `NetherrackBlock.performBonemeal`（`NetherrackBlock.java:46-73`）。
bool netherrackBonemeal(World &world, Pos pos, const BlockState &) {
  bool foundRed = false;
  bool foundBlue = false;
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        const BlockState s =
            world.getBlock({pos.x + dx, pos.y + dy, pos.z + dz});
        if (s.is(Blocks::WARPED_NYLIUM))
          foundBlue = true;
        if (s.is(Blocks::CRIMSON_NYLIUM))
          foundRed = true;
        if (foundBlue && foundRed)
          break;
      }
      if (foundBlue && foundRed)
        break;
    }
    if (foundBlue && foundRed)
      break;
  }
  if (foundBlue && foundRed) {
    world.setBlock(pos, (world.random.nextInt() < 0)
                            ? Blocks::WARPED_NYLIUM.defaultState()
                            : Blocks::CRIMSON_NYLIUM.defaultState(),
                   3);
  } else if (foundBlue) {
    world.setBlock(pos, Blocks::WARPED_NYLIUM.defaultState(), 3);
  } else if (foundRed) {
    world.setBlock(pos, Blocks::CRIMSON_NYLIUM.defaultState(), 3);
  }
  return true;
}

// ---- performBonemeal（新增分支） ----

// `StemBlock.performBonemeal`（`StemBlock.java:124-132`）：
// `Math.min(7, AGE + Mth.nextInt(random, 2, 5))`；到 7 时原版会立刻调用一次
// `newState.randomTick`。
// TODO(Batch 3 / StemBlock.java:129-131)：这里的即时 `randomTick` 需要
// `RandomTickAccess`（当前签名还不带 `Random&`），因此只做状态推进；果实生成
// 会由下一次随机刻补上，与「已到 7 但不立刻结果」存在一个随机刻粒度的 observable 差异。
bool stemBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = parseIntProp(state, "age", -1);
  if (age < 0 || age >= 7)
    return false;
  const int nextAge = std::min(7, age + 2 + world.random.nextInt(4));
  world.setBlock(pos, state.with("age", std::to_string(nextAge)), 2);
  return true;
}

// `SweetBerryBushBlock.performBonemeal`（`SweetBerryBushBlock.java:157-161`）：
// `Math.min(3, AGE + 1)`。
bool sweetBerryBushBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = parseIntProp(state, "age", -1);
  if (age < 0)
    return false;
  world.setBlock(pos, state.with("age", std::to_string(std::min(3, age + 1))),
                 2);
  return true;
}

// `CocoaBlock.performBonemeal`（`CocoaBlock.java:117-120`）：`AGE + 1`。
bool cocoaBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = parseIntProp(state, "age", -1);
  if (age < 0)
    return false;
  world.setBlock(pos, state.with("age", std::to_string(age + 1)), 2);
  return true;
}

// `BambooSaplingBlock.performBonemeal` -> `growBamboo`
//（`BambooSaplingBlock.java:86-93`）：在上方放置 `bamboo[leaves=small]`。
bool bambooSaplingBonemeal(World &world, Pos pos, const BlockState &) {
  world.setBlock(pos.relative(Direction::Up),
                 Blocks::BAMBOO.defaultState().with("leaves", "small"), 3);
  return true;
}

// `BambooStalkBlock.performBonemeal`（`BambooStalkBlock.java:173-192`）与
// `BambooStalkBlock.growBamboo`（`BambooStalkBlock.java:217-236`）。
// 26.1 的 `growBamboo` 依 `heightAbove` 决定 `leaves`：最顶格 `large`、
// 次顶格 `small`、其余 `none`，并按 `age` 与高度产出 `stage`。
bool bambooStalkBonemeal(World &world, Pos pos, const BlockState &) {
  int heightAbove = bambooHeightAboveUpToMax(world, pos);
  const int heightBelow = bambooHeightBelowUpToMax(world, pos);
  int totalHeight = heightAbove + heightBelow + 1;
  const int newBamboo = 1 + world.random.nextInt(2);
  bool grewAny = false;
  for (int i = 0; i < newBamboo; ++i) {
    const Pos topPos{pos.x, pos.y + heightAbove, pos.z};
    const BlockState topState = world.getBlock(topPos);
    const Pos growthPos{topPos.x, topPos.y + 1, topPos.z};
    if (totalHeight >= 16 || topState.getView("stage") == "1" ||
        !world.getBlock(growthPos).isAir() ||
        !isInsideWorldY(world, growthPos.y)) {
      break;
    }
    // `growBamboo`：顶端新格 `leaves=large`，整株最顶以下一格为 `small`。
    world.setBlock(topPos, topState.with("leaves", "small"), 3);
    world.setBlock(growthPos,
                   topState.with("leaves", "large")
                       .with("age", totalHeight >= 11 ? "true" : "false"),
                   3);
    ++heightAbove;
    ++totalHeight;
    grewAny = true;
  }
  return grewAny;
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

// `TallGrassBlock.performBonemeal`（`TallGrassBlock.java:43-46`）：
// `DoublePlantBlock.placeAt(level, grown.defaultBlockState(), pos, 2)`。
bool tallGrassBonemeal(World &world, Pos pos, const BlockState &state) {
  const BlockState grown = state.is(Blocks::FERN)
                               ? Blocks::LARGE_FERN.defaultState()
                               : Blocks::TALL_GRASS.defaultState();
  world.setBlock(pos, grown.with("half", "lower"), 3);
  world.setBlock(pos.relative(Direction::Up), grown.with("half", "upper"), 3);
  return true;
}

// `TallFlowerBlock.performBonemeal`（`TallFlowerBlock.java:35-38`）：
// `popResource(level, pos, new ItemStack(this))`——掉落自身物品。
bool tallFlowerBonemeal(World &world, Pos pos, const BlockState &state) {
  const Item *item = itemForBlock(state.block());
  if (!item)
    return false;
  world.spawnItem(pos, itemStack(item->name(), 1));
  return true;
}

// `FlowerBedBlock.performBonemeal`（`FlowerBedBlock.java:94-102`）：
// `AMOUNT < 4` 时 +1，否则掉落自身。
bool flowerBedBonemeal(World &world, Pos pos, const BlockState &state) {
  const int amount = parseIntProp(state, "flower_amount", 1);
  if (amount < 4) {
    world.setBlock(pos, state.with("flower_amount", std::to_string(amount + 1)),
                   2);
    return true;
  }
  const Item *item = itemForBlock(state.block());
  if (!item)
    return false;
  world.spawnItem(pos, itemStack(item->name(), 1));
  return true;
}

// `BushBlock.performBonemeal`（`BushBlock.java:43-46`）与
// `FireflyBushBlock.performBonemeal`（`FireflyBushBlock.java:60-63`）：
// `findSpreadableNeighbourPos(...).ifPresent(p -> setBlockAndUpdate(p, defaultBlockState()))`。
bool bushSpreadBonemeal(World &world, Pos pos, const BlockState &state) {
  const auto target = findSpreadableNeighbourPos(world, pos, state);
  if (!target)
    return false;
  world.setBlock(*target, state.block().defaultState(), 3);
  return true;
}

// `TallDryGrassBlock.performBonemeal`（`TallDryGrassBlock.java:51-55`）。
bool tallDryGrassBonemeal(World &world, Pos pos, const BlockState &) {
  const auto target = findSpreadableNeighbourPos(
      world, pos, Blocks::SHORT_DRY_GRASS.defaultState());
  if (!target)
    return false;
  world.setBlock(*target, Blocks::SHORT_DRY_GRASS.defaultState(), 3);
  return true;
}

// `ShortDryGrassBlock.performBonemeal`（`ShortDryGrassBlock.java:49-52`）。
bool shortDryGrassBonemeal(World &world, Pos pos, const BlockState &) {
  world.setBlock(pos, Blocks::TALL_DRY_GRASS.defaultState(), 3);
  return true;
}

// `RootedDirtBlock.performBonemeal`（`RootedDirtBlock.java:34-37`）。
bool rootedDirtBonemeal(World &world, Pos pos, const BlockState &) {
  world.setBlock(pos.relative(Direction::Down),
                 Blocks::HANGING_ROOTS.defaultState(), 3);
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

// `HangingMossBlock.performBonemeal`（`HangingMossBlock.java:127-133`）。
bool hangingMossBonemeal(World &world, Pos pos, const BlockState &state) {
  const Pos tipPos = hangingMossTip(world, pos).relative(Direction::Down);
  if (!world.getBlock(tipPos).isAir())
    return false;
  world.setBlock(tipPos, state.with("tip", "true"), 3);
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
  if (&block == &Blocks::WHEAT || &block == &Blocks::CARROTS ||
      &block == &Blocks::POTATOES) {
    i.isValidBonemealTarget = &cropIsValidBonemealTarget<7>;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &cropBonemeal<7>;
  } else if (&block == &Blocks::BEETROOTS) {
    i.isValidBonemealTarget = &cropIsValidBonemealTarget<3>;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &cropBonemeal<3>;
  } else if (&block == &Blocks::PUMPKIN_STEM || &block == &Blocks::MELON_STEM) {
    // `StemBlock`：AGE 上限 7，`performBonemeal` 走 `Mth.nextInt(random, 2, 5)`
    // 并在到达 7 时触发一次 `randomTick`。
    i.isValidBonemealTarget = &stemIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &stemBonemeal;
  } else if (&block == &Blocks::SWEET_BERRY_BUSH) {
    i.isValidBonemealTarget = &sweetBerryBushIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &sweetBerryBushBonemeal;
  } else if (&block == &Blocks::COCOA) {
    i.isValidBonemealTarget = &cocoaIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &cocoaBonemeal;
  } else if (&block == &Blocks::BAMBOO_SAPLING) {
    i.isValidBonemealTarget = &bambooSaplingIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &bambooSaplingBonemeal;
  } else if (&block == &Blocks::BAMBOO) {
    i.isValidBonemealTarget = &bambooStalkIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &bambooStalkBonemeal;
  } else if (&block == &Blocks::MANGROVE_PROPAGULE) {
    // `MangrovePropaguleBlock` 只覆写 `performBonemeal`，判定沿用 `SaplingBlock`。
    i.isValidBonemealTarget = &saplingIsValidBonemealTarget;
    i.isBonemealSuccess = &saplingIsBonemealSuccess;
    i.performBonemeal = &mangrovePropaguleBonemeal;
  } else if (block.isSapling()) {
    i.isValidBonemealTarget = &saplingIsValidBonemealTarget;
    i.isBonemealSuccess = &saplingIsBonemealSuccess;
    i.performBonemeal = &saplingBonemeal;
  } else if (&block == &Blocks::AZALEA || &block == &Blocks::FLOWERING_AZALEA) {
    i.isValidBonemealTarget = &azaleaIsValidBonemealTarget;
    i.isBonemealSuccess = &azaleaIsBonemealSuccess;
    i.performBonemeal = &azaleaBonemeal;
  } else if (&block == &Blocks::CAVE_VINES ||
             &block == &Blocks::CAVE_VINES_PLANT) {
    i.isValidBonemealTarget = &caveVinesIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &caveVinesBonemeal;
  } else if (&block == &Blocks::KELP || &block == &Blocks::KELP_PLANT) {
    i.isValidBonemealTarget = &kelpIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &kelpBonemeal;
  } else if (&block == &Blocks::WEEPING_VINES ||
             &block == &Blocks::WEEPING_VINES_PLANT) {
    i.isValidBonemealTarget = &weepingVinesIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &weepingVinesBonemeal;
  } else if (&block == &Blocks::TWISTING_VINES ||
             &block == &Blocks::TWISTING_VINES_PLANT) {
    i.isValidBonemealTarget = &twistingVinesIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &twistingVinesBonemeal;
  } else if (&block == &Blocks::SHORT_GRASS || &block == &Blocks::FERN) {
    i.isValidBonemealTarget = &tallGrassIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &tallGrassBonemeal;
  } else if (&block == &Blocks::SEAGRASS) {
    i.isValidBonemealTarget = &seagrassIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &seagrassBonemeal;
  } else if (&block == &Blocks::SEA_PICKLE) {
    i.isValidBonemealTarget = &seaPickleIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &seaPickleBonemeal;
  } else if (&block == &Blocks::SUNFLOWER || &block == &Blocks::LILAC ||
             &block == &Blocks::ROSE_BUSH || &block == &Blocks::PEONY ||
             &block == &Blocks::PITCHER_PLANT) {
    i.isValidBonemealTarget = &alwaysValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &tallFlowerBonemeal;
  } else if (&block == &Blocks::PINK_PETALS || &block == &Blocks::WILDFLOWERS) {
    i.isValidBonemealTarget = &alwaysValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &flowerBedBonemeal;
  } else if (&block == &Blocks::BUSH || &block == &Blocks::FIREFLY_BUSH) {
    i.isValidBonemealTarget = &bushSpreadIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &bushSpreadBonemeal;
  } else if (&block == &Blocks::SHORT_DRY_GRASS) {
    i.isValidBonemealTarget = &shortDryGrassIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &shortDryGrassBonemeal;
  } else if (&block == &Blocks::TALL_DRY_GRASS) {
    i.isValidBonemealTarget = &tallDryGrassIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &tallDryGrassBonemeal;
  } else if (&block == &Blocks::ROOTED_DIRT) {
    i.isValidBonemealTarget = &rootedDirtIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &rootedDirtBonemeal;
  } else if (&block == &Blocks::PALE_HANGING_MOSS) {
    i.isValidBonemealTarget = &hangingMossIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &hangingMossBonemeal;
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
  } else if (&block == &Blocks::NETHERRACK) {
    // `NetherrackBlock` 的 `performBonemeal` 只做纯方块替换，无地物依赖。
    i.isValidBonemealTarget = &netherrackIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
    i.performBonemeal = &netherrackBonemeal;
  } else if (&block == &Blocks::RED_MUSHROOM ||
             &block == &Blocks::BROWN_MUSHROOM) {
    // TODO(Batch 2)：`performBonemeal` 需在实时世界放置
    // `huge_red_mushroom` / `huge_brown_mushroom`。
    // 阻塞点见 `docs/batch2-bonemeal-collision.md`：`ConfiguredFeature::place` 的
    // 形参是 `WorldGenRegion&`，实时世界无法构造（需要 `ProtoChunk` 中心区块）。
    i.isValidBonemealTarget = &mushroomIsValidBonemealTarget;
    i.isBonemealSuccess = &mushroomIsBonemealSuccess;
  } else if (&block == &Blocks::CRIMSON_FUNGUS ||
             &block == &Blocks::WARPED_FUNGUS) {
    // TODO(Batch 2)：`performBonemeal` 需放置 `crimson/warped_fungus` 地物。
    i.isValidBonemealTarget = &netherFungusIsValidBonemealTarget;
    i.isBonemealSuccess = &netherFungusIsBonemealSuccess;
  } else if (&block == &Blocks::CRIMSON_NYLIUM ||
             &block == &Blocks::WARPED_NYLIUM) {
    // TODO(Batch 2)：`performBonemeal` 需放置 `*_forest_vegetation_bonemeal`、
    // `nether_sprouts_bonemeal`、`twisting_vines_bonemeal` 三个地物。
    i.isValidBonemealTarget = &aboveAirAndInsideBuildHeight;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
  } else if (&block == &Blocks::GRASS_BLOCK) {
    // TODO(Batch 2)：`GrassBlock.performBonemeal` 的 128 次草原扩散需要
    // `grass_bonemeal`（placed feature）与生物群系 `getBoneMealFeatures`。
    i.isValidBonemealTarget = &aboveAirAndInsideBuildHeight;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
  } else if (&block == &Blocks::MOSS_BLOCK ||
             &block == &Blocks::PALE_MOSS_BLOCK) {
    // TODO(Batch 2)：`BonemealableFeaturePlacerBlock.performBonemeal` 需放置
    // `moss_patch_bonemeal` / `pale_moss_patch_bonemeal`（`VegetationPatch`）。
    i.isValidBonemealTarget = &featurePlacerIsValidBonemealTarget;
    i.isBonemealSuccess = &alwaysBonemealSuccess;
  }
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
