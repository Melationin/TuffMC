// 水生 / 冰雪 / 流体家族：`Coral*`、`Seagrass*`、`SeaPickle`、`BubbleColumn`、`Frogspawn`、
// `*Dripleaf*`、`FrostedIce`、`Ice`、`SnowLayer`、`LiquidBlock` 挂钩。

#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace tuff {
namespace {

// ---- LiquidBlock hooks ----
void liquidOnPlaceHook(World &world, Pos p, const BlockState &state,
                       const BlockState &, bool) {
  liquidOnPlace(world, p, state);
}

void liquidNeighborChangedHook(World &world, Pos p, const BlockState &state,
                               const BlockRef &, bool) {
  liquidNeighborChanged(world, p, state);
}

BlockState liquidUpdateShapeHook(World &world, Pos p, const BlockState &state,
                                 Direction, Pos, const BlockState &neighbor) {
  liquidUpdateShape(world, p, state, neighbor);
  return state;
}

// ---- FrostedIceBlock ----
bool frostedIceFewerNeighborsThan(World &world, Pos p, int limit) {
  int count = 0;
  for (Direction d : detail::kAllDirections) {
    if (world.getBlock(p.relative(d)).is(Blocks::FROSTED_ICE)) {
      if (++count >= limit)
        return false;
    }
  }
  return true;
}

void frostedIceMelt(World &world, Pos p) {
  world.setBlock(p, Blocks::WATER.defaultState(), 3);
}

bool frostedIceSlightlyMelt(World &world, Pos p, const BlockState &state) {
  const int age = propertyValue(state, PropertyKind::Age, 0);
  if (age < 3) {
    world.setBlock(
        p, state.with(PropertyKind::Age, static_cast<std::uint8_t>(age + 1)),
        2);
    return false;
  }
  frostedIceMelt(world, p);
  return true;
}

void frostedIceOnPlace(World &world, Pos p, const BlockState &state,
                       const BlockState &, bool) {
  world.scheduleTick(p, state.block(), 60 + world.random.nextInt(61));
}

// `FrostedIceBlock.tick` 是 26.1 里三个真正消费 `RandomSource` 的 `tick` 覆写
// 之一（另两个是 `EyeblossomBlock` / `FrogspawnBlock`）。这里改用签名传入的
// `random`——`World::tickBlockAt` 传的就是 `world.random` 本身，因此数值序列
// 与改动前逐次调用完全一致（同一对象、同一顺序）。
void frostedIceTick(World &world, Pos p, const BlockState &state,
                    Random &random) {
  if (random.nextInt(3) == 0 ||
      frostedIceFewerNeighborsThan(world, p, 4)) {
    const int age = propertyValue(state, PropertyKind::Age, 0);
    int brightness = 0;
    if (!world.dimension().hasSkyLight) {
      brightness = world.blockBrightness(p).value_or(0);
    } else if (world.skyBrightness(p).has_value() ||
               world.blockBrightness(p).has_value()) {
      brightness = world.maxLocalRawBrightness(p, world.skyDarken);
    } else if (world.canSeeSky(p.relative(Direction::Up))) {
      brightness = std::max(0, 15 - world.skyDarken);
    }
    if (brightness > 11 - age - lightPropertiesOf(state).dampening &&
        frostedIceSlightlyMelt(world, p, state)) {
      for (Direction d : detail::kAllDirections) {
        const Pos np = p.relative(d);
        const BlockState neighbor = world.getBlock(np);
        if (neighbor.is(Blocks::FROSTED_ICE) &&
            !frostedIceSlightlyMelt(world, np, neighbor)) {
          world.scheduleTick(np, neighbor.block(), 20 + random.nextInt(21));
        }
      }
      return;
    }
  }
  world.scheduleTick(p, state.block(), 20 + random.nextInt(21));
}

void frostedIceNeighborChanged(World &world, Pos p, const BlockState &state,
                               const BlockRef &source, bool) {
  if (source.block() == &Blocks::FROSTED_ICE &&
      frostedIceFewerNeighborsThan(world, p, 2)) {
    (void)state;
    frostedIceMelt(world, p);
  }
}

// ---- Seagrass / TallSeagrass ----
BlockState seagrassUpdateShape(World &world, Pos p, const BlockState &state,
                               Direction, Pos, const BlockState &) {
  const Pos below = p.relative(Direction::Down);
  const BlockState support = world.getBlock(below);
  const bool survives =
      faceSturdy(world, below, support, Direction::Up) &&
      !world.hasBlockTag(support, "minecraft:cannot_support_seagrass")
           .value_or(false);
  if (!survives)
    return airState();
  world.scheduleFluidTick(p, FluidRef(Fluids::water()),
                          Fluids::water().tickDelay());
  return state;
}

BlockState tallSeagrassUpdateShape(World &world, Pos p, const BlockState &state,
                                   Direction direction, Pos,
                                   const BlockState &neighbor) {
  const bool lower = state.getView("half") == "lower";
  if (((lower && direction == Direction::Up) ||
       (!lower && direction == Direction::Down)) &&
      (!neighbor.is(Blocks::TALL_SEAGRASS) ||
       neighbor.getView("half") == state.getView("half")))
    return airState();
  const Pos below = p.relative(Direction::Down);
  const BlockState support = world.getBlock(below);
  const bool survives =
      lower
          ? faceSturdy(world, below, support, Direction::Up) &&
                !world.hasBlockTag(support, "minecraft:cannot_support_seagrass")
                     .value_or(false)
          : support.is(Blocks::TALL_SEAGRASS) &&
                support.getView("half") == "lower";
  return survives ? state : airState();
}

// ---- Coral classification & ticks ----
BlockState coralFanUpdateShape(World &world, Pos p, const BlockState &state,
                               Direction direction, Pos, const BlockState &) {
  const Direction supportDirection =
      isDeadCoralWallFan(state) ? opposite(directionOf(state))
                                : Direction::Down;
  if (direction == supportDirection && !coralCanSurvive(world, p, state))
    return airState();
  return state;
}

// 珊瑚族的注册表分类。26.1 的 `Blocks.java` 里这 40 个珊瑚方块在命名上完全规则，
// 无需为它们扩大 `BlockClassFlag` 位域：
//   - `CoralBlock`：`[dead_]<color>_coral_block`
//   - `CoralPlantBlock`：`[dead_]<color>_coral`（无 `_block` / `_fan`）
// 死珊瑚在 26.1 里是纯 `Block`，**没有** `tick` 覆写；只有活的那四个类才有。
bool isLiveCoralName(std::string_view shortName) {
  return !shortName.starts_with("dead_");
}

bool isCoralBlockBlock(const Block &block) {
  return isLiveCoralName(block.shortName()) &&
         block.shortName().ends_with("_coral_block");
}

bool isCoralPlantBlock(const Block &block) {
  const std::string_view n = block.shortName();
  return isLiveCoralName(n) && n.ends_with("_coral") &&
         !n.ends_with("_coral_block") && !n.ends_with("_coral_fan") &&
         !n.ends_with("_coral_wall_fan");
}

// 珊瑚活/死变体映射。原版由 `new CoralBlock(deadBlock, ...)` 把死方块存进
// `deadBlock` 字段；本引擎按 `Blocks` 的命名约定（`<x>` <-> `dead_<x>`）解析。
const Block *deadCoralVariant(const Block &alive) {
  const std::string_view shortName = alive.shortName();
  if (shortName.starts_with("dead_"))
    return nullptr;
  std::string deadName("minecraft:dead_");
  deadName.append(shortName);
  return findBlockByName(deadName);
}

bool coralScanForWater(World &world, Pos pos) {
  for (Direction d : detail::kAllDirections) {
    if (fluidHasTag(fluidStateOf(world.getBlock(pos.relative(d))).getType(),
                    FluidTag::Water))
      return true;
  }
  return false;
}

bool coralPlantScanForWater(World &world, Pos pos, const BlockState &state) {
  if (waterloggedOf(state))
    return true;
  return coralScanForWater(world, pos);
}

void coralBlockTick(World &world, Pos pos, const BlockState &state, Random &) {
  if (coralScanForWater(world, pos))
    return;
  if (const Block *dead = deadCoralVariant(state.block()))
    world.setBlock(pos, dead->defaultState(), 2);
}

void coralPlantOrFanTickBody(World &world, Pos pos, const BlockState &state) {
  if (coralPlantScanForWater(world, pos, state))
    return;
  const Block *dead = deadCoralVariant(state.block());
  if (!dead)
    return;
  world.setBlock(
      pos,
      dead->defaultState().with(PropertyKind::Waterlogged, std::uint8_t{0}), 2);
}

void coralPlantTick(World &world, Pos pos, const BlockState &state, Random &) {
  coralPlantOrFanTickBody(world, pos, state);
}

void coralFanTick(World &world, Pos pos, const BlockState &state, Random &) {
  coralPlantOrFanTickBody(world, pos, state);
}

void coralWallFanTick(World &world, Pos pos, const BlockState &state,
                      Random &) {
  if (coralPlantScanForWater(world, pos, state))
    return;
  const Block *dead = deadCoralVariant(state.block());
  if (!dead)
    return;
  world.setBlock(
      pos,
      dead->defaultState()
          .with(PropertyKind::Waterlogged, std::uint8_t{0})
          .with(PropertyKind::Facing,
                static_cast<std::uint8_t>(
                    propertyValue(state, PropertyKind::Facing, 0))),
      2);
}

// ---- BubbleColumnBlock ----
bool bubbleColumnCanOccupy(const BlockState &occupyState) {
  if (occupyState.is(Blocks::BUBBLE_COLUMN))
    return true;
  const FluidState fluid = fluidStateOf(occupyState);
  return fluidHasTag(fluid.getType(), FluidTag::Water) &&
         isLiquidBlock(occupyState) && fluid.isSource() &&
         fluid.getAmount() >= 8;
}

void bubbleColumnUpdateColumn(World &world, Pos occupyAt) {
  const BlockState occupyState = world.getBlock(occupyAt);
  if (!bubbleColumnCanOccupy(occupyState))
    return;
  const Pos belowPos = occupyAt.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  BlockState columnState;
  if (belowState.is(Blocks::BUBBLE_COLUMN)) {
    columnState = belowState;
  } else if (world
                 .hasBlockTag(belowState,
                              "minecraft:enables_bubble_column_push_up")
                 .value_or(false)) {
    columnState = Blocks::BUBBLE_COLUMN.defaultState().with(PropertyKind::Drag,
                                                            std::uint8_t{0});
  } else if (world
                 .hasBlockTag(belowState,
                              "minecraft:enables_bubble_column_drag_down")
                 .value_or(false)) {
    columnState = Blocks::BUBBLE_COLUMN.defaultState().with(PropertyKind::Drag,
                                                            std::uint8_t{1});
  } else {
    columnState = occupyState.is(Blocks::BUBBLE_COLUMN)
                      ? Blocks::WATER.defaultState()
                      : occupyState;
  }
  world.setBlock(occupyAt, columnState, 2);
  Pos pos = occupyAt.relative(Direction::Up);
  while (bubbleColumnCanOccupy(world.getBlock(pos))) {
    if (!world.setBlock(pos, columnState, 2))
      return;
    pos = pos.relative(Direction::Up);
  }
}

void bubbleColumnTick(World &world, Pos pos, const BlockState &, Random &) {
  bubbleColumnUpdateColumn(world, pos);
}

// ---- BigDripleaf / BigDripleafStem / SmallDripleaf ----
int bigDripleafTiltDelay(int tilt) {
  if (tilt == 1 || tilt == 2) // Tilt.UNSTABLE / Tilt.PARTIAL
    return 10;
  if (tilt == 3) // Tilt.FULL
    return 100;
  return -1;
}

float dripleafTiltPitch(Pos pos, std::int64_t gameTime) noexcept {
  std::uint64_t x = static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) |
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.y)) << 21) |
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z)) << 42);
  x ^= static_cast<std::uint64_t>(gameTime) * 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  x ^= (x >> 31);
  const float unit =
      static_cast<float>((x >> 40) & 0xFFFFFFu) / static_cast<float>(1u << 24);
  return 0.8f + unit * 0.4f;
}

void bigDripleafSetTilt(World &world, Pos pos, const BlockState &state,
                        int tilt) {
  const int previousTilt =
      static_cast<int>(propertyValue(state, PropertyKind::Tilt, 0));
  world.setBlock(
      pos, state.with(PropertyKind::Tilt, static_cast<std::uint8_t>(tilt)), 2);
  // `Tilt.UNSTABLE` (1) has `causesVibration == false` in 26.1 `Tilt.java`.
  if (tilt != 1 && tilt != previousTilt) {
    world.gameEvent(GameEventId::BlockChange, pos);
  }
  if (tilt == 0 && previousTilt != 0) {
    world.playSound("minecraft:block.big_dripleaf.tilt_up", SoundSource::Blocks,
                    pos, 1.0f, dripleafTiltPitch(pos, world.gameTime()));
  } else if (tilt == 2 || tilt == 3) {
    world.playSound("minecraft:block.big_dripleaf.tilt_down",
                    SoundSource::Blocks, pos, 1.0f,
                    dripleafTiltPitch(pos, world.gameTime()));
  }
}

void bigDripleafTick(World &world, Pos pos, const BlockState &state, Random &) {
  if (world.hasNeighborSignal(pos)) {
    bigDripleafSetTilt(world, pos, state, 0 /* Tilt.NONE */);
    return;
  }
  const int tilt =
      static_cast<int>(propertyValue(state, PropertyKind::Tilt, 0));
  if (tilt == 1 /* UNSTABLE */ || tilt == 2 /* PARTIAL */) {
    const int next = tilt + 1;
    bigDripleafSetTilt(world, pos, state, next);
    const int delay = bigDripleafTiltDelay(next);
    if (delay != -1)
      world.scheduleTick(pos, state.block(), delay);
  } else if (tilt == 3 /* FULL */) {
    bigDripleafSetTilt(world, pos, state, 0 /* Tilt.NONE */);
  }
}

bool bigDripleafStemCanSurvive(World &world, Pos pos) {
  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
  const bool belowOk =
      belowState.is(Blocks::BIG_DRIPLEAF_STEM) ||
      world.hasBlockTag(belowState, "minecraft:supports_big_dripleaf")
          .value_or(false);
  const bool aboveOk = aboveState.is(Blocks::BIG_DRIPLEAF_STEM) ||
                       aboveState.is(Blocks::BIG_DRIPLEAF);
  return belowOk && aboveOk;
}

void bigDripleafStemTick(World &world, Pos pos, const BlockState &, Random &) {
  if (!bigDripleafStemCanSurvive(world, pos))
    detail::destroyBlockWithFluidFallback(world, pos, true);
}

// ---- FrogspawnBlock ----
bool frogspawnMayPlaceOn(World &world, Pos pos) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  const FluidState belowFluid = fluidStateOf(belowState);
  const bool supported =
      fluidHasTag(belowFluid.getType(), FluidTag::Water) ||
      world.hasBlockTag(belowState, "minecraft:supports_frogspawn")
          .value_or(false);
  return supported && fluidStateOf(world.getBlock(pos)).isEmpty();
}

// TODO: `FrogspawnBlock.spawnTadpoles`（`FrogspawnBlock.java:130-150`）：
//   `int n = random.nextInt(2, 6)`；每只 `Tadpole` 用
//   `Mth.clamp(random.nextDouble(), 0.2F, 0.7999999970197678)` 分别偏移 x/z，
//   `y = pos.getY() - 0.5`，`yRot = random.nextInt(1, 361)`，再
//   `setPersistenceRequired()` + `addFreshEntity`。
//
// 阻塞点：`minecraft:tadpole` 在 `src/world/entity/mob.cpp:126` 的 `kMobTypeSpecs`
// 里**没有** `MobSpecFlag::Supported`（只有 `kBaby16 | kWater`），
// 因此 `createMob("minecraft:tadpole")` 会走到
// `tuff: createMob rejected non-mob or unsupported type` 分支并返回 nullptr。
// 也就是说本仓库把蝌蚪登记成「已知但未实现行为」的生物，不能生成。
// 强行生成只会打印错误并返回空，属于用空实现冒充，因此这里保留 TODO，
// **不做**部分实现、也不消耗 `random.nextInt(2, 6)` 等随机数（否则会改变随机流）。

void frogspawnTick(World &world, Pos pos, const BlockState &, Random &random) {
  if (!frogspawnMayPlaceOn(world, pos)) {
    detail::destroyBlockWithFluidFallback(world, pos, false);
    return;
  }
  // `hatchFrogspawn`：`destroyBlock(level, pos)`（不掉落）+ 音效 + 蝌蚪。
  detail::destroyBlockWithFluidFallback(world, pos, false);
  world.playSound("minecraft:block.frogspawn.hatch", SoundSource::Blocks, pos,
                  1.0f, 1.0f);
  // TODO: `FrogspawnBlock.spawnTadpoles` 见上方 TODO——`minecraft:tadpole` 在 `mob.cpp` 里缺 `MobSpecFlag::Supported`，
  // `createMob` 会拒绝，无法生成实体。这里**不**消耗任何随机数。
  (void)random;
}

// ---- Interactions / Placement / Bonemeal ----
std::optional<BlockState>
coralFanGetStateForPlacement(World &world, const Block &block,
                             const BlockPlaceContext &ctx) {
  const BlockState base = block.defaultState();
  const auto directions = detail::orderedPlacementDirections(ctx);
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

bool bigDripleafCanReplace(const BlockState &oldState) {
  return oldState.isAir() || oldState.is(Blocks::WATER) ||
         oldState.is(Blocks::SMALL_DRIPLEAF);
}

bool bigDripleafCanGrowInto(const World &world, Pos pos) {
  return detail::isInsideWorldY(world, pos.y) &&
         bigDripleafCanReplace(world.getBlock(pos));
}

bool bigDripleafCanPlaceAt(const World &world, Pos pos) {
  return bigDripleafCanGrowInto(world, pos);
}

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

void bigDripleafPlaceWithRandomHeight(World &world, Random &random,
                                      Pos stemBottomPos, Direction facing) {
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

bool seagrassIsValidBonemealTarget(const World &world, Pos pos,
                                   const BlockState &) {
  return world.getBlock(pos.relative(Direction::Up)).is(Blocks::WATER);
}

bool seaPickleIsValidBonemealTarget(const World &world, Pos pos,
                                    const BlockState &state) {
  if (state.getView("waterlogged") != "true")
    return false;
  return blockHasTag(world.getBlock(pos.relative(Direction::Down)),
                     "minecraft:coral_blocks")
      .value_or(false);
}

bool bigDripleafIsValidBonemealTarget(const World &world, Pos pos,
                                      const BlockState &) {
  return bigDripleafCanGrowInto(world, pos.relative(Direction::Up));
}

bool bigDripleafStemIsValidBonemealTarget(const World &world, Pos pos,
                                          const BlockState &) {
  const auto headPos = detail::growingPlantHeadPos(
      world, pos, Blocks::BIG_DRIPLEAF_STEM, Blocks::BIG_DRIPLEAF,
      Direction::Up);
  if (!headPos)
    return false;
  return bigDripleafCanPlaceAt(world, headPos->relative(Direction::Up));
}

bool bigDripleafStemBonemeal(World &world, Pos pos, const BlockState &state) {
  const auto forwardPos = detail::growingPlantHeadPos(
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

bool seagrassBonemeal(World &world, Pos pos, const BlockState &) {
  const Pos above = pos.relative(Direction::Up);
  world.setBlock(pos,
                 Blocks::TALL_SEAGRASS.defaultState().with("half", "lower"), 2);
  world.setBlock(above,
                 Blocks::TALL_SEAGRASS.defaultState().with("half", "upper"), 2);
  return true;
}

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

bool smallDripleafBonemeal(World &world, Pos pos, const BlockState &state) {
  if (state.getView("half") == "lower") {
    const Pos above = pos.relative(Direction::Up);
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

// ---- Random ticks ----
RandomTickResult snowLayerRandomTick(RandomTickAccess &level, Pos pos,
                                     const BlockState &state, Random &random) {
  const auto blockLight = level.blockBrightness(pos);
  if (!blockLight)
    return RandomTickResult::Unsupported;
  if (*blockLight <= 11)
    return RandomTickResult::Applied;
  // Per 26.1 snow.json + Block.getDrops(null THIS_ENTITY), melting without a
  // breaking entity fails the entity_properties("this", {}) condition and
  // yields 0 drops; generic JSON LootTable evaluation remains a separate TODO.
  if (!level.dropBlockResources(pos, state, random))
    return RandomTickResult::Unsupported;
  level.removeBlock(pos, false);
  return RandomTickResult::Applied;
}

RandomTickResult iceRandomTick(RandomTickAccess &level, Pos pos,
                               const BlockState &state, Random &) {
  const auto blockLight = level.blockBrightness(pos);
  if (!blockLight)
    return RandomTickResult::Unsupported;
  const int dampening = static_cast<int>(lightPropertiesOf(state).dampening);
  if (*blockLight <= 11 - dampening)
    return RandomTickResult::Applied;
  if (level.waterEvaporates()) {
    level.removeBlock(pos, false);
  } else {
    level.setBlockAndUpdate(pos, Blocks::WATER.defaultState());
    level.neighborChanged(pos, Blocks::WATER.name());
  }
  return RandomTickResult::Applied;
}

RandomTickResult lavaRandomTick(RandomTickAccess &level, Pos pos,
                                const BlockState &state, Random &random) {
  return fluidStateOf(state).randomTick(level, pos, random);
}

} // namespace

namespace detail {

void bindAquaticBlockBehaviours(Block &block, BlockBehaviours &b) {
  static constexpr auto kEntries = std::to_array<BlockBehavioursEntry>({
      {&Blocks::SEAGRASS,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &seagrassUpdateShape;
       }},
      {&Blocks::TALL_SEAGRASS,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &tallSeagrassUpdateShape;
       }},
      {&Blocks::FROSTED_ICE,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &frostedIceOnPlace;
         beh.tick = &frostedIceTick;
         beh.neighborChanged = &frostedIceNeighborChanged;
       }},
      {&Blocks::BUBBLE_COLUMN,
       [](Block &, BlockBehaviours &beh) {
         beh.tick = &bubbleColumnTick;
       }},
      {&Blocks::BIG_DRIPLEAF,
       [](Block &, BlockBehaviours &beh) {
         beh.tick = &bigDripleafTick;
       }},
      {&Blocks::BIG_DRIPLEAF_STEM,
       [](Block &, BlockBehaviours &beh) {
         beh.tick = &bigDripleafStemTick;
       }},
      {&Blocks::FROGSPAWN,
       [](Block &, BlockBehaviours &beh) {
         beh.tick = &frogspawnTick;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  if (!bindFromMap(kMap, block, b)) {
    if (block.isLiquid()) {
      b.onPlace = &liquidOnPlaceHook;
      b.neighborChanged = &liquidNeighborChangedHook;
      b.updateShape = &liquidUpdateShapeHook;
    } else if ((block.isCoralFan() || block.isCoralWallFan()) &&
               block.supported()) {
      b.updateShape = &coralFanUpdateShape;
    }
  }

  if (isCoralBlockBlock(block)) {
    b.tick = &coralBlockTick;
  } else if (isLiveCoralName(block.shortName()) && block.isCoralWallFan()) {
    b.tick = &coralWallFanTick;
  } else if (isLiveCoralName(block.shortName()) && block.isCoralFan()) {
    b.tick = &coralFanTick;
  } else if (isCoralPlantBlock(block)) {
    b.tick = &coralPlantTick;
  }
}

void bindAquaticRandomTick(Block &block, BlockBehaviours &b) {
  static constexpr auto kEntries = std::to_array<BlockBehavioursEntry>({
      {&Blocks::LAVA,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &lavaRandomTick;
       }},
      {&Blocks::SNOW,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &snowLayerRandomTick;
       }},
      {&Blocks::ICE,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &iceRandomTick;
       }},
      {&Blocks::FROSTED_ICE,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &iceRandomTick;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  bindFromMap(kMap, block, b);
}

void bindAquaticInteractions(Block &block, BlockInteractionBehaviours &i) {
  static constexpr auto kEntries = std::to_array<BlockInteractionEntry>({
      {&Blocks::SNOW,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canBeReplaced = [](const BlockState &s, const BlockPlaceContext &) {
           return propertyValue(s, PropertyKind::Layers, 1) == 1;
         };
       }},
      {&Blocks::SEAGRASS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &seagrassIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &seagrassBonemeal;
       }},
      {&Blocks::SEA_PICKLE,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &seaPickleIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &seaPickleBonemeal;
       }},
      {&Blocks::BIG_DRIPLEAF,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &bigDripleafIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &bigDripleafBonemeal;
       }},
      {&Blocks::BIG_DRIPLEAF_STEM,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &bigDripleafStemIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &bigDripleafStemBonemeal;
       }},
      {&Blocks::SMALL_DRIPLEAF,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &alwaysValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &smallDripleafBonemeal;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockInteractionEntry>(kEntries));
  bindFromMap(kMap, block, i);

  if ((block.isCoralFan() || block.isCoralWallFan()) && block.supported()) {
    i.getStateForPlacement = &coralFanGetStateForPlacement;
    i.canSurvive = &coralCanSurvive;
  }
}

} // namespace detail
} // namespace tuff
