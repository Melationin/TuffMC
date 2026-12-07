// 水生 / 冰雪 / 流体家族：`Coral*`、`Seagrass*`、`SeaPickle`、`BubbleColumn`、`Frogspawn`、
// `*Dripleaf*`、`FrostedIce`、`Ice`、`SnowLayer`、`Sponge`、`WetSponge`、`TurtleEgg`、`LiquidBlock` 挂钩。

#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <algorithm>
#include <array>
#include <deque>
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
  // Matches IceBlock.melt (IceBlock.java:60-67): evaporate in ultrawarm
  // dimensions; otherwise replace with water and notify water at pos.
  if (world.waterEvaporates) {
    world.removeBlock(p, false);
  } else {
    world.setBlock(p, Blocks::WATER.defaultState(), 3);
    world.neighborChanged(p, Blocks::WATER);
  }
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
      !world.hasTag(support, BlockTag::CannotSupportSeagrass);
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
                !world.hasTag(support, BlockTag::CannotSupportSeagrass)
          : support.is(Blocks::TALL_SEAGRASS) &&
                support.getView("half") == "lower";
  return survives ? state : airState();
}

// ---- Coral classification, placement, survival & ticks ----
// 珊瑚族的注册表分类。26.1 的 `Blocks.java` 里这 40 个珊瑚方块在命名与类标记上完全规则，
// 不依赖 `block.supported()`，确保切换注册表支持标记前后行为一致：
//   - `CoralBlock`（5 活）：`<color>_coral_block`
//   - `CoralPlantBlock` / `BaseCoralPlantBlock`（5 活 + 5 死）：`[dead_]<color>_coral`
//   - `CoralFanBlock` / `BaseCoralFanBlock`（5 活 + 5 死）：`isCoralFan() && !isCoralWallFan()`
//   - `CoralWallFanBlock` / `BaseCoralWallFanBlock`（5 活 + 5 死）：`isCoralWallFan()`
bool isCoralBlockBlock(const Block &block) {
  return vanillaBlockTagContainsName(BlockTag::CoralBlocks, block.name());
}

bool isCoralPlantBlock(const Block &block) {
  return vanillaBlockTagContainsName(BlockTag::CoralPlants, block.name());
}

bool isLiveCoralWallFan(const Block &block) {
  return vanillaBlockTagContainsName(BlockTag::WallCorals, block.name());
}

bool isLiveCoralFan(const Block &block) {
  return block.isCoralFan() &&
         vanillaBlockTagContainsName(BlockTag::Corals, block.name());
}

bool isDeadCoralPlantBlock(const Block &block) {
  return &block == &Blocks::DEAD_TUBE_CORAL ||
         &block == &Blocks::DEAD_BRAIN_CORAL ||
         &block == &Blocks::DEAD_BUBBLE_CORAL ||
         &block == &Blocks::DEAD_FIRE_CORAL ||
         &block == &Blocks::DEAD_HORN_CORAL;
}

struct CoralFanPair {
  const Block *floor;
  const Block *wall;
};

const Block *wallCoralFanForFloor(const Block &floorBlock) {
  static constexpr std::array<CoralFanPair, 10> kPairs{{
      {&Blocks::TUBE_CORAL_FAN, &Blocks::TUBE_CORAL_WALL_FAN},
      {&Blocks::BRAIN_CORAL_FAN, &Blocks::BRAIN_CORAL_WALL_FAN},
      {&Blocks::BUBBLE_CORAL_FAN, &Blocks::BUBBLE_CORAL_WALL_FAN},
      {&Blocks::FIRE_CORAL_FAN, &Blocks::FIRE_CORAL_WALL_FAN},
      {&Blocks::HORN_CORAL_FAN, &Blocks::HORN_CORAL_WALL_FAN},
      {&Blocks::DEAD_TUBE_CORAL_FAN, &Blocks::DEAD_TUBE_CORAL_WALL_FAN},
      {&Blocks::DEAD_BRAIN_CORAL_FAN, &Blocks::DEAD_BRAIN_CORAL_WALL_FAN},
      {&Blocks::DEAD_BUBBLE_CORAL_FAN, &Blocks::DEAD_BUBBLE_CORAL_WALL_FAN},
      {&Blocks::DEAD_FIRE_CORAL_FAN, &Blocks::DEAD_FIRE_CORAL_WALL_FAN},
      {&Blocks::DEAD_HORN_CORAL_FAN, &Blocks::DEAD_HORN_CORAL_WALL_FAN},
  }};
  for (const auto &pair : kPairs) {
    if (pair.floor == &floorBlock)
      return pair.wall;
  }
  return nullptr;
}

bool coralPlantTypeCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction facing = state.block().isCoralWallFan()
                               ? directionOf(state, Direction::North)
                               : Direction::Up;
  const Pos support = pos.relative(opposite(facing));
  return faceSturdy(world, support, world.getBlock(support), facing);
}

BlockState applyCoralWaterlogging(World &world, Pos pos, BlockState state) {
  const FluidState replacedFluid = fluidStateOf(world.getBlock(pos));
  const bool wet = fluidHasTag(replacedFluid.getType(), FluidTag::Water) &&
                   replacedFluid.isFull();
  return state.with(PropertyKind::Waterlogged,
                    wet ? std::uint8_t{1} : std::uint8_t{0});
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

void tryScheduleCoralDieTick(World &world, Pos pos, const BlockState &state) {
  if (!coralPlantScanForWater(world, pos, state))
    world.scheduleTick(pos, state.block(), 60 + world.random.nextInt(40));
}

void liveCoralPlantTypeOnPlace(World &world, Pos pos, const BlockState &state,
                               const BlockState &, bool) {
  tryScheduleCoralDieTick(world, pos, state);
}

BlockState coralBlockUpdateShape(World &world, Pos pos, const BlockState &state,
                                 Direction, Pos, const BlockState &) {
  if (!coralScanForWater(world, pos))
    world.scheduleTick(pos, state.block(), 60 + world.random.nextInt(40));
  return state;
}

BlockState coralPlantTypeUpdateShape(World &world, Pos pos,
                                     const BlockState &state,
                                     Direction direction, Pos,
                                     const BlockState &) {
  const Direction supportDirection =
      state.block().isCoralWallFan() ? opposite(directionOf(state, Direction::North))
                                     : Direction::Down;
  if (direction == supportDirection &&
      !coralPlantTypeCanSurvive(world, pos, state)) {
    return airState();
  }
  if (waterloggedOf(state)) {
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  }
  if (world.hasTag(state, BlockTag::Corals) ||
      world.hasTag(state, BlockTag::WallCorals))
    tryScheduleCoralDieTick(world, pos, state);
  return state;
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
      belowFluid.isSourceOfType(Fluids::water()) ||
      world.hasBlockTag(belowState, "minecraft:supports_frogspawn")
          .value_or(false);
  return supported && fluidStateOf(world.getBlock(pos)).isEmpty();
}

void frogspawnOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &, bool) {
  const int delay = 3600 + world.random.nextInt(12000 - 3600);
  world.scheduleTick(pos, state.block(), delay);
}

BlockState frogspawnUpdateShape(World &world, Pos pos, const BlockState &state,
                                Direction, Pos, const BlockState &) {
  return frogspawnMayPlaceOn(world, pos) ? state : airState();
}

bool frogspawnCanSurvive(World &world, Pos pos, const BlockState &) {
  return frogspawnMayPlaceOn(world, pos);
}

void frogspawnSpawnTadpoles(World &world, Pos pos, Random &random) {
  const int tadpoleAmount = 2 + random.nextInt(4);
  for (int i = 1; i <= tadpoleAmount; ++i) {
    auto tadpole = createMob(world, "minecraft:tadpole");
    if (!tadpole)
      continue;
    const double xPos =
        static_cast<double>(pos.x) +
        std::clamp(random.nextDouble(), static_cast<double>(0.2f),
                   0.7999999970197678);
    const double zPos =
        static_cast<double>(pos.z) +
        std::clamp(random.nextDouble(), static_cast<double>(0.2f),
                   0.7999999970197678);
    const float yRot = static_cast<float>(1 + random.nextInt(360));
    tadpole->setPos(xPos, static_cast<double>(pos.y) - 0.5, zPos);
    tadpole->oldPosition = tadpole->position;
    tadpole->yaw = yRot;
    tadpole->oldYaw = yRot;
    tadpole->pitch = 0.0f;
    tadpole->oldPitch = 0.0f;
    tadpole->setYHeadRot(yRot);
    tadpole->yHeadRotO = yRot;
    tadpole->yBodyRot = yRot;
    tadpole->yBodyRotO = yRot;
    tadpole->setPersistenceRequired();
    tadpole->setSpawnReason(EntitySpawnReason::Breeding);
    world.addEntity(std::move(tadpole));
  }
}

void frogspawnTick(World &world, Pos pos, const BlockState &, Random &random) {
  if (!frogspawnMayPlaceOn(world, pos)) {
    detail::destroyBlockWithFluidFallback(world, pos, false);
    return;
  }
  detail::destroyBlockWithFluidFallback(world, pos, false);
  world.playSound("minecraft:block.frogspawn.hatch", SoundSource::Blocks, pos,
                  1.0f, 1.0f);
  frogspawnSpawnTadpoles(world, pos, random);
}

// ---- SpongeBlock & WetSpongeBlock ----
bool spongeRemoveWaterBreadthFirstSearch(World &world, Pos startPos) {
  struct BfsNode {
    Pos pos;
    int depth;
  };
  std::deque<BfsNode> queue;
  phmap::flat_hash_set<Pos, PosHash> visited;
  queue.push_back({startPos, 0});
  int count = 0;

  while (!queue.empty()) {
    const BfsNode node = queue.front();
    queue.pop_front();
    if (!visited.insert(node.pos).second)
      continue;

    bool accept = false;
    if (node.pos == startPos) {
      accept = true;
    } else if (world.isLoaded(node.pos)) {
      const BlockState state = world.getBlock(node.pos);
      const FluidState fluid = fluidStateOf(state);
      if (fluidHasTag(fluid.getType(), FluidTag::Water)) {
        if (state.is(Blocks::BUBBLE_COLUMN)) {
          world.setBlock(node.pos, airState(), 11);
          accept = true;
        } else if (isLiquidBlock(state)) {
          world.setBlock(node.pos, airState(), fluid.isSource() ? 11 : 3);
          accept = true;
        } else if (state.block().isWaterloggedHost() &&
                   waterloggedOf(state)) {
          world.setBlock(
              node.pos, state.with(PropertyKind::Waterlogged, std::uint8_t{0}),
              3);
          if (!state.block().canSurvive(world, node.pos, state)) {
            detail::destroyBlockWithFluidFallback(world, node.pos, true);
          }
          accept = true;
        } else if (state.is(Blocks::KELP) || state.is(Blocks::KELP_PLANT) ||
                   state.is(Blocks::SEAGRASS) ||
                   state.is(Blocks::TALL_SEAGRASS)) {
          BlockLootOptions opts;
          std::shared_ptr<BlockEntity> be;
          if (state.block().hasBlockEntity()) {
            be = world.getBlockEntity(node.pos);
            opts.blockEntity = be.get();
          }
          world.dropBlockLoot(node.pos, state, opts);
          world.setBlock(node.pos, airState(), 3);
          accept = true;
        }
      }
    }

    if (accept) {
      if (++count >= 65)
        return count > 1;
      if (node.depth < 6) {
        for (Direction dir : detail::kAllDirections) {
          queue.push_back({node.pos.relative(dir), node.depth + 1});
        }
      }
    }
  }
  return count > 1;
}

void spongeTryAbsorbWater(World &world, Pos pos) {
  if (spongeRemoveWaterBreadthFirstSearch(world, pos)) {
    world.setBlock(pos, Blocks::WET_SPONGE.defaultState(), 2);
    world.playSound("minecraft:block.sponge.absorb", SoundSource::Blocks, pos,
                    1.0f, 1.0f);
  }
}

void spongeOnPlace(World &world, Pos pos, const BlockState &state,
                   const BlockState &oldState, bool) {
  if (!oldState.is(state.block()))
    spongeTryAbsorbWater(world, pos);
}

void spongeNeighborChanged(World &world, Pos pos, const BlockState &,
                           const BlockRef &, bool) {
  spongeTryAbsorbWater(world, pos);
}

void wetSpongeOnPlace(World &world, Pos pos, const BlockState &,
                      const BlockState &, bool) {
  if (world.waterEvaporates) {
    world.setBlock(pos, Blocks::SPONGE.defaultState(), 3);
    world.levelEvent(LevelEvents::PARTICLES_WATER_EVAPORATING, pos, 0);
    world.playSound("minecraft:block.wet_sponge.dries", SoundSource::Blocks,
                    pos, 1.0f, (1.0f + world.random.nextFloat() * 0.2f) * 0.7f);
  }
}

// ---- TurtleEggBlock ----
bool turtleEggOnSand(const World &world, Pos pos) {
  return world
      .hasBlockTag(world.getBlock(pos.relative(Direction::Down)),
                   "minecraft:sand")
      .value_or(false);
}

void turtleEggDecreaseEggs(World &world, Pos pos, const BlockState &state) {
  world.playSound("minecraft:entity.turtle.egg_break", SoundSource::Blocks, pos,
                  0.7f, 0.9f + world.random.nextFloat() * 0.2f);
  const int numberOfEggs = detail::parseIntProp(state, "eggs", 1);
  if (numberOfEggs <= 1) {
    detail::destroyBlockWithFluidFallback(world, pos, false);
  } else {
    world.setBlock(pos, state.with("eggs", std::to_string(numberOfEggs - 1)),
                   2);
    world.gameEvent(GameEventId::BlockDestroy, pos,
                    GameEventContext::of(state));
    world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, pos,
                               state);
  }
}

bool turtleEggCanDestroyEgg(const World &world, const Entity &entity) {
  if (entity.typeName() == "minecraft:turtle" ||
      entity.typeName() == "minecraft:bat") {
    return false;
  }
  if (!entity.isLiving())
    return false;
  return entity.isPlayer() || world.rules.mobGriefing;
}

void turtleEggDestroyEgg(World &world, const BlockState &state, Pos pos,
                         const Entity &entity, int randomness) {
  if (state.is(Blocks::TURTLE_EGG) && turtleEggCanDestroyEgg(world, entity) &&
      world.random.nextInt(randomness) == 0) {
    turtleEggDecreaseEggs(world, pos, state);
  }
}

void turtleEggOnPlace(World &world, Pos pos, const BlockState &,
                      const BlockState &, bool) {
  if (turtleEggOnSand(world, pos)) {
    world.levelEvent(LevelEvents::PARTICLES_TURTLE_EGG_PLACEMENT, pos, 15);
  }
}

bool turtleEggCanBeReplaced(const BlockState &state,
                            const BlockPlaceContext &ctx) {
  if (!ctx.sneaking && ctx.heldItem &&
      ctx.heldItem->id() == "minecraft:turtle_egg" &&
      detail::parseIntProp(state, "eggs", 1) < 4) {
    return true;
  }
  return state.block().metadata().replaceable;
}

std::optional<BlockState>
turtleEggGetStateForPlacement(World &world, const Block &block,
                              const BlockPlaceContext &ctx) {
  const BlockState existing = world.getBlock(ctx.targetPos);
  if (existing.is(Blocks::TURTLE_EGG)) {
    const int eggs = detail::parseIntProp(existing, "eggs", 1);
    return existing.with("eggs", std::to_string(std::min(4, eggs + 1)));
  }
  return block.defaultState();
}

void turtleEggPlayerDestroy(World &world, Pos pos, const BlockState &state) {
  turtleEggDecreaseEggs(world, pos, state);
}

// ---- Interactions / Placement / Bonemeal ----
std::optional<BlockState>
coralBlockGetStateForPlacement(World &world, const Block &block,
                               const BlockPlaceContext &ctx) {
  if (!coralScanForWater(world, ctx.targetPos))
    world.scheduleTick(ctx.targetPos, block, 60 + world.random.nextInt(40));
  return block.defaultState();
}

std::optional<BlockState>
coralPlantGetStateForPlacement(World &world, const Block &block,
                               const BlockPlaceContext &ctx) {
  return applyCoralWaterlogging(world, ctx.targetPos, block.defaultState());
}

std::optional<BlockState>
coralWallFanGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  const BlockState base =
      applyCoralWaterlogging(world, ctx.targetPos, block.defaultState());
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (d == Direction::Up || d == Direction::Down)
      continue;
    const BlockState candidate =
        base.with("facing", directionName(opposite(d)));
    if (coralPlantTypeCanSurvive(world, ctx.targetPos, candidate))
      return candidate;
  }
  return std::nullopt;
}

std::optional<BlockState>
coralFanGetStateForPlacement(World &world, const Block &block,
                             const BlockPlaceContext &ctx) {
  const Block *wallBlock = wallCoralFanForFloor(block);
  const std::optional<BlockState> wall =
      wallBlock ? coralWallFanGetStateForPlacement(world, *wallBlock, ctx)
                : std::nullopt;
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (d == Direction::Up)
      continue;
    if (d == Direction::Down) {
      const BlockState floor =
          applyCoralWaterlogging(world, ctx.targetPos, block.defaultState());
      if (coralPlantTypeCanSurvive(world, ctx.targetPos, floor))
        return floor;
    } else if (wall) {
      return wall;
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
  return world.hasTag(world.getBlock(pos.relative(Direction::Down)),
                      BlockTag::CoralBlocks);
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
          if (world.hasTag(world.getBlock(p.relative(Direction::Down)),
                           BlockTag::CoralBlocks)) {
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

RandomTickResult turtleEggRandomTick(RandomTickAccess &level, Pos pos,
                                     const BlockState &state, Random &random) {
  const float chance = level.turtleEggHatchChance();
  if (!(chance > 0.0f && random.nextFloat() < chance))
    return RandomTickResult::Applied;
  const Pos below = pos.relative(Direction::Down);
  const auto onSand = level.hasBlockTag(level.getBlock(below), "minecraft:sand");
  if (!onSand)
    return RandomTickResult::Unsupported;
  if (!*onSand)
    return RandomTickResult::Applied;

  const int hatch = detail::parseIntView(state.getView("hatch"), 0);
  if (hatch < 2) {
    level.playSound("minecraft:entity.turtle.egg_crack", SoundSource::Blocks,
                    pos, 0.7f, 0.9f + random.nextFloat() * 0.2f);
    level.setBlock(pos, state.with("hatch", detail::intDigitView(hatch + 1)),
                   2);
    level.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(state));
  } else {
    level.playSound("minecraft:entity.turtle.egg_hatch", SoundSource::Blocks,
                    pos, 0.7f, 0.9f + random.nextFloat() * 0.2f);
    level.removeBlock(pos, false);
    level.gameEvent(GameEventId::BlockDestroy, pos,
                    GameEventContext::of(state));
    const int eggs = detail::parseIntView(state.getView("eggs"), 1);
    for (int i = 0; i < eggs; ++i) {
      level.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, pos,
                                 state);
      (void)level.spawnHatchedTurtle(pos, i);
    }
  }
  return RandomTickResult::Applied;
}

} // namespace

namespace detail {

void turtleEggStepOn(World &world, Pos pos, const BlockState &state,
                     Entity &entity) {
  if (!entity.isSteppingCarefully())
    turtleEggDestroyEgg(world, state, pos, entity, 100);
}

void turtleEggFallOn(World &world, Pos pos, const BlockState &state,
                     Entity &entity, double fallDistance) {
  if (dynamic_cast<const Zombie *>(&entity) == nullptr)
    turtleEggDestroyEgg(world, state, pos, entity, 3);
  entity.causeFallDamage(world, fallDistance, 1.0f, DamageKind::Fall);
}

void frogspawnEntityInside(World &world, Pos pos, const BlockState &,
                           Entity &entity, InsideBlockEffectApplier &, bool) {
  if (entity.typeName() == "minecraft:falling_block")
    detail::destroyBlockWithFluidFallback(world, pos, false);
}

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
         beh.onPlace = &frogspawnOnPlace;
         beh.updateShape = &frogspawnUpdateShape;
         beh.tick = &frogspawnTick;
       }},
      {&Blocks::SPONGE,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &spongeOnPlace;
         beh.neighborChanged = &spongeNeighborChanged;
       }},
      {&Blocks::WET_SPONGE,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &wetSpongeOnPlace;
       }},
      {&Blocks::TURTLE_EGG,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &turtleEggOnPlace;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  if (!bindFromMap(kMap, block, b)) {
    if (block.isLiquid()) {
      b.onPlace = &liquidOnPlaceHook;
      b.neighborChanged = &liquidNeighborChangedHook;
      b.updateShape = &liquidUpdateShapeHook;
    }
  }

  if (isCoralBlockBlock(block)) {
    b.tick = &coralBlockTick;
    b.updateShape = &coralBlockUpdateShape;
  } else if (isLiveCoralWallFan(block)) {
    b.onPlace = &liveCoralPlantTypeOnPlace;
    b.tick = &coralWallFanTick;
    b.updateShape = &coralPlantTypeUpdateShape;
  } else if (isLiveCoralFan(block)) {
    b.onPlace = &liveCoralPlantTypeOnPlace;
    b.tick = &coralFanTick;
    b.updateShape = &coralPlantTypeUpdateShape;
  } else if (isCoralPlantBlock(block)) {
    b.onPlace = &liveCoralPlantTypeOnPlace;
    b.tick = &coralPlantTick;
    b.updateShape = &coralPlantTypeUpdateShape;
  } else if (isDeadCoralPlantBlock(block) || block.isCoralFan() ||
             block.isCoralWallFan()) {
    b.updateShape = &coralPlantTypeUpdateShape;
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
      {&Blocks::TURTLE_EGG,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &turtleEggRandomTick;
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
      {&Blocks::FROGSPAWN,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &frogspawnCanSurvive;
       }},
      {&Blocks::TURTLE_EGG,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canBeReplaced = &turtleEggCanBeReplaced;
         ib.getStateForPlacement = &turtleEggGetStateForPlacement;
         ib.playerDestroy = &turtleEggPlayerDestroy;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockInteractionEntry>(kEntries));
  bindFromMap(kMap, block, i);

  if (isCoralBlockBlock(block)) {
    i.getStateForPlacement = &coralBlockGetStateForPlacement;
  } else if (block.isCoralWallFan()) {
    i.getStateForPlacement = &coralWallFanGetStateForPlacement;
    i.canSurvive = &coralPlantTypeCanSurvive;
  } else if (block.isCoralFan()) {
    i.getStateForPlacement = &coralFanGetStateForPlacement;
    i.canSurvive = &coralPlantTypeCanSurvive;
  } else if (isCoralPlantBlock(block) || isDeadCoralPlantBlock(block)) {
    i.getStateForPlacement = &coralPlantGetStateForPlacement;
    i.canSurvive = &coralPlantTypeCanSurvive;
  }
}

} // namespace detail
} // namespace tuff
