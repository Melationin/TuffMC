// 水生 / 冰雪 / 流体家族：`Coral*`、`Seagrass*`、`SeaPickle`、`BubbleColumn`、`Frogspawn`、
// `*Dripleaf*`、`FrostedIce`、`Ice`、`SnowLayer`、`Sponge`、`WetSponge`、`TurtleEgg`、`LiquidBlock` 挂钩。

#ifdef TUFF_CARPET
#include "mods/carpet/mechanisms.hpp"
#endif
#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "world/block/blocks/fluid_env_world_traits.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/blocks/liquid_callbacks.hpp"
#include "tuff/world/entity/mob_base.hpp"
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

// ---- FrostedIceBlock ----
void frostedIceOnPlace(World &world, Pos p, const BlockState &state,
                       const BlockState &oldState, bool movedByPiston) {
  aquatic_sim::frostedIceOnPlaceT(world, p, state, oldState, movedByPiston);
}

// `FrostedIceBlock.tick` 是 26.1 里三个真正消费 `RandomSource` 的 `tick` 覆写
// 之一（另两个是 `EyeblossomBlock` / `FrogspawnBlock`）。这里改用签名传入的
// `random`——`World::tickBlockAt` 传的就是 `world.random` 本身，因此数值序列
// 与改动前逐次调用完全一致（同一对象、同一顺序）。
void frostedIceTick(World &world, Pos p, const BlockState &state, Random &) {
  aquatic_sim::frostedIceTickT(world, p, state);
}

void frostedIceNeighborChanged(World &world, Pos p, const BlockState &state,
                               const BlockRef &source, bool movedByPiston) {
  aquatic_sim::frostedIceNeighborChangedT(world, p, state, source,
                                          movedByPiston);
}

// ---- Seagrass / TallSeagrass ----
BlockState seagrassUpdateShape(World &world, Pos p, const BlockState &state,
                               Direction dir, Pos neighborPos,
                               const BlockState &neighbor) {
  return aquatic_sim::seagrassUpdateShapeT(world, p, state, dir, neighborPos,
                                           neighbor);
}

BlockState tallSeagrassUpdateShape(World &world, Pos p, const BlockState &state,
                                   Direction direction, Pos neighborPos,
                                   const BlockState &neighbor) {
  return aquatic_sim::tallSeagrassUpdateShapeT(world, p, state, direction,
                                               neighborPos, neighbor);
}

// ---- Coral classification, placement, survival & ticks ----
bool isCoralBlockBlock(const Block &block) {
  return aquatic_sim::isCoralBlockBlock(block);
}

bool isCoralPlantBlock(const Block &block) {
  return aquatic_sim::isCoralPlantBlock(block);
}

bool isLiveCoralWallFan(const Block &block) {
  return aquatic_sim::isLiveCoralWallFan(block);
}

bool isLiveCoralFan(const Block &block) {
  return aquatic_sim::isLiveCoralFan(block);
}

bool isDeadCoralPlantBlock(const Block &block) {
  return aquatic_sim::isDeadCoralPlantBlock(block);
}

#ifdef TUFF_CARPET
bool coralBonemealTarget(const World &world, Pos pos, const BlockState &state) {
  const bool enabled = carpet::renewableCoral == "expanded" ||
                       (carpet::renewableCoral == "true" &&
                        isCoralPlantBlock(state.block()));
  return enabled && waterloggedOf(state) &&
         fluidHasTag(fluidStateOf(world.getBlock(pos.relative(Direction::Up)))
                         .getType(),
                     FluidTag::Water);
}

// Blocks.java assigns the same MapColor to each living family. The normal
// map renderer reports WATER for waterlogged plants, so use the block color.
std::uint8_t coralColor(const BlockState &s) {
  if (s.is(Blocks::TUBE_CORAL) || s.is(Blocks::TUBE_CORAL_FAN) ||
      s.is(Blocks::TUBE_CORAL_BLOCK))
    return 25; // BLUE
  if (s.is(Blocks::BRAIN_CORAL) || s.is(Blocks::BRAIN_CORAL_FAN) ||
      s.is(Blocks::BRAIN_CORAL_BLOCK))
    return 20; // PINK
  if (s.is(Blocks::BUBBLE_CORAL) || s.is(Blocks::BUBBLE_CORAL_FAN) ||
      s.is(Blocks::BUBBLE_CORAL_BLOCK))
    return 24; // PURPLE
  if (s.is(Blocks::FIRE_CORAL) || s.is(Blocks::FIRE_CORAL_FAN) ||
      s.is(Blocks::FIRE_CORAL_BLOCK))
    return 28; // RED
  if (s.is(Blocks::HORN_CORAL) || s.is(Blocks::HORN_CORAL_FAN) ||
      s.is(Blocks::HORN_CORAL_BLOCK))
    return 18; // YELLOW
  return blockMapColorId(s);
}

bool coralBonemeal(World &world, Pos pos, const BlockState &plant) {
  if (!coralBonemealTarget(world, pos, plant))
    return false;
  const int variant = world.random.nextInt(3);
  const auto color = coralColor(plant);
  BlockState coral = plant;
  // FertilizableCoral keeps the last tag member if there is no color match.
  for (const auto &id : world.tagBundle().blocks.members(
           static_cast<std::uint16_t>(BlockTag::CoralBlocks))) {
    if (const Block *block = findBlockByName(id)) {
      coral = block->defaultState();
      if (coralColor(coral) == color)
        break;
    }
  }
  world.setBlock(pos, Blocks::WATER.defaultState(), 260); // 26.1 UPDATE_NONE
  if (!carpet::growCoral(world, pos, coral, variant)) {
    world.setBlock(pos, plant, 3);
    return false;
  }
  if (world.random.nextInt(10) == 0) {
    // Java evaluates the three offset arguments left to right.
    const int x = world.random.nextInt(16) - 8;
    const int y = world.random.nextInt(8);
    const int z = world.random.nextInt(16) - 8;
    const Pos target = pos.offset(x, y, z);
    if (world.hasTag(world.getBlock(target), BlockTag::CoralBlocks))
      world.setBlock(target, Blocks::WET_SPONGE.defaultState(), 3);
  }
  return true;
}
#endif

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
  return aquatic_sim::coralPlantTypeCanSurviveT(world, pos, state);
}

BlockState applyCoralWaterlogging(World &world, Pos pos, BlockState state) {
  const FluidState replacedFluid = fluidStateOf(world.getBlock(pos));
  const bool wet = fluidHasTag(replacedFluid.getType(), FluidTag::Water) &&
                   replacedFluid.isFull();
  return state.with(PropertyKind::Waterlogged,
                    wet ? std::uint8_t{1} : std::uint8_t{0});
}

bool coralScanForWater(World &world, Pos pos) {
  return aquatic_sim::coralScanForWaterT(world, pos);
}

void coralBlockTick(World &world, Pos pos, const BlockState &state, Random &) {
  aquatic_sim::coralBlockTickT(world, pos, state);
}

void coralPlantTick(World &world, Pos pos, const BlockState &state, Random &) {
  aquatic_sim::coralPlantTickT(world, pos, state);
}

void coralFanTick(World &world, Pos pos, const BlockState &state, Random &) {
  aquatic_sim::coralFanTickT(world, pos, state);
}

void coralWallFanTick(World &world, Pos pos, const BlockState &state,
                      Random &) {
  aquatic_sim::coralWallFanTickT(world, pos, state);
}

void liveCoralPlantTypeOnPlace(World &world, Pos pos, const BlockState &state,
                               const BlockState &oldState, bool movedByPiston) {
  aquatic_sim::liveCoralPlantTypeOnPlaceT(world, pos, state, oldState,
                                          movedByPiston);
}

BlockState coralBlockUpdateShape(World &world, Pos pos, const BlockState &state,
                                 Direction dir, Pos neighborPos,
                                 const BlockState &neighbor) {
  return aquatic_sim::coralBlockUpdateShapeT(world, pos, state, dir,
                                             neighborPos, neighbor);
}

BlockState coralPlantTypeUpdateShape(World &world, Pos pos,
                                     const BlockState &state,
                                     Direction direction, Pos neighborPos,
                                     const BlockState &neighbor) {
  return aquatic_sim::coralPlantTypeUpdateShapeT(world, pos, state, direction,
                                                 neighborPos, neighbor);
}

// ---- BigDripleaf / BigDripleafStem / SmallDripleaf ----
void bigDripleafTick(World &world, Pos pos, const BlockState &state, Random &) {
  aquatic_sim::bigDripleafTickT(world, pos, state);
}

void bigDripleafStemTick(World &world, Pos pos, const BlockState &state,
                         Random &) {
  aquatic_sim::bigDripleafStemTickT(world, pos, state);
}

// ---- FrogspawnBlock ----
void frogspawnOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &oldState, bool movedByPiston) {
  aquatic_sim::frogspawnOnPlaceT(world, pos, state, oldState, movedByPiston);
}

BlockState frogspawnUpdateShape(World &world, Pos pos, const BlockState &state,
                                Direction dir, Pos neighborPos,
                                const BlockState &neighbor) {
  return aquatic_sim::frogspawnUpdateShapeT(world, pos, state, dir, neighborPos,
                                            neighbor);
}

bool frogspawnCanSurvive(World &world, Pos pos, const BlockState &) {
  return aquatic_sim::frogspawnMayPlaceOnT(world, pos);
}

void frogspawnTick(World &world, Pos pos, const BlockState &state, Random &) {
  aquatic_sim::frogspawnTickT(world, pos, state);
}

// ---- SpongeBlock & WetSpongeBlock ----
void spongeOnPlace(World &world, Pos pos, const BlockState &state,
                   const BlockState &oldState, bool movedByPiston) {
  aquatic_sim::spongeOnPlaceT(world, pos, state, oldState, movedByPiston);
}

void spongeNeighborChanged(World &world, Pos pos, const BlockState &state,
                           const BlockRef &source, bool movedByPiston) {
  aquatic_sim::spongeNeighborChangedT(world, pos, state, source, movedByPiston);
}

void wetSpongeOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &oldState, bool movedByPiston) {
  aquatic_sim::wetSpongeOnPlaceT(world, pos, state, oldState, movedByPiston);
}

// ---- TurtleEggBlock ----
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

void turtleEggOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &oldState, bool movedByPiston) {
  aquatic_sim::turtleEggOnPlaceT(world, pos, state, oldState, movedByPiston);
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
  if (!bindFromMap(kMap, block, b))
    aquatic_sim::bindLiquidCallbacks<World, Random &>(block, b);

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

#ifdef TUFF_CARPET
  if (isCoralPlantBlock(block) || isLiveCoralFan(block)) {
    i.isValidBonemealTarget = &coralBonemealTarget;
    i.isBonemealSuccess = [](World &, Random &random, Pos, const BlockState &) {
      return random.nextFloat() < 0.15;
    };
    i.performBonemeal = &coralBonemeal;
  }
#endif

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
