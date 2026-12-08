// `CropBlock`、`BeetrootBlock`、`TorchflowerCropBlock`、`PitcherCropBlock`、
// `StemBlock`、`SweetBerryBushBlock`、`CocoaBlock`、`NetherWartBlock`、
// `FarmlandBlock`、`DirtPathBlock` 行为与随机刻实现。

#include "world/block/blocks/block_families_internal.hpp"

#include "tuff/core/shapes.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>

namespace tuff {
namespace detail {
World *tryWorldFromRandomTickAccess(RandomTickAccess &access) noexcept;
} // namespace detail
namespace {

// ---------------------------------------------------------------------------
// 通用支撑 / 耕地 / 土径 / 作物 / 可可豆 / 茎 / 甜浆果辅助
// ---------------------------------------------------------------------------
bool cropHasSupportTag(World &world, Pos pos, std::string_view tag) {
  return world.hasBlockTag(world.getBlock(pos.relative(Direction::Down)), tag)
      .value_or(false);
}

template <const char *Tag>
bool cropTaggedCanSurvive(World &world, Pos pos, const BlockState &) {
  return cropHasSupportTag(world, pos, Tag);
}

template <const char *Tag>
BlockState cropTaggedUpdateShape(World &world, Pos pos, const BlockState &state,
                                   Direction, Pos, const BlockState &) {
  return cropHasSupportTag(world, pos, Tag) ? state : airState();
}

template <const char *Tag>
std::optional<BlockState>
cropTaggedGetStateForPlacement(World &world, const Block &block,
                               const BlockPlaceContext &ctx) {
  if (!cropHasSupportTag(world, ctx.targetPos, Tag))
    return std::nullopt;
  return block.defaultState();
}

inline constexpr char kTagVegetation[] = "minecraft:supports_vegetation";
inline constexpr char kTagCrops[] = "minecraft:supports_crops";
inline constexpr char kTagNetherWart[] = "minecraft:supports_nether_wart";
inline constexpr char kTagPumpkinStem[] = "minecraft:supports_pumpkin_stem";
inline constexpr char kTagMelonStem[] = "minecraft:supports_melon_stem";

bool cropSufficientLight(World &world, Pos pos) {
  const auto b = world.rawBrightness(pos);
  return !b || *b >= 8;
}

bool cropCanSurvive(World &world, Pos pos, const BlockState &) {
  return cropSufficientLight(world, pos) &&
         cropHasSupportTag(world, pos, kTagCrops);
}

BlockState cropUpdateShape(World &world, Pos pos, const BlockState &state,
                           Direction, Pos, const BlockState &) {
  return cropCanSurvive(world, pos, state) ? state : airState();
}

std::optional<BlockState>
cropGetStateForPlacement(World &world, const Block &block,
                         const BlockPlaceContext &ctx) {
  const BlockState def = block.defaultState();
  return cropCanSurvive(world, ctx.targetPos, def)
             ? std::optional<BlockState>{def}
             : std::nullopt;
}

void cropRavagerEntityInside(World &world, Pos pos, const BlockState &,
                             Entity &entity, InsideBlockEffectApplier &, bool) {
  if (dynamic_cast<const Ravager *>(&entity) != nullptr &&
      world.rules.mobGriefing) {
    detail::destroyBlockWithFluidFallback(world, pos, true);
  }
}

// ---- PitcherCropBlock ----
bool pitcherCropCanSurvive(World &world, Pos pos, const BlockState &state) {
  if (state.getView("half", "lower") == "upper") {
    const BlockState below = world.getBlock(pos.relative(Direction::Down));
    return below.is(Blocks::PITCHER_CROP) &&
           below.getView("half", "lower") == "lower";
  }
  return cropSufficientLight(world, pos) &&
         cropHasSupportTag(world, pos, kTagCrops);
}

BlockState pitcherCropUpdateShape(World &world, Pos pos,
                                  const BlockState &state, Direction direction,
                                  Pos, const BlockState &neighbor) {
  const int age = detail::parseIntView(state.getView("age"), 0);
  if (age >= 3) {
    const std::string_view half = state.getView("half", "lower");
    const bool isLower = (half == "lower");
    if ((direction != Direction::Up && direction != Direction::Down) ||
        isLower != (direction == Direction::Up) ||
        (neighbor.is(Blocks::PITCHER_CROP) &&
         neighbor.getView("half", "lower") != half)) {
      return (isLower && direction == Direction::Down &&
              !pitcherCropCanSurvive(world, pos, state))
                 ? airState()
                 : state;
    }
    return airState();
  }
  return pitcherCropCanSurvive(world, pos, state) ? state : airState();
}

std::optional<BlockState>
pitcherCropGetStateForPlacement(World &world, const Block &block,
                                const BlockPlaceContext &ctx) {
  const BlockState def = block.defaultState();
  return pitcherCropCanSurvive(world, ctx.targetPos, def)
             ? std::optional<BlockState>{def}
             : std::nullopt;
}

void pitcherCropPlayerWillDestroy(World &world, Pos pos,
                                  const BlockState &state, bool creative,
                                  const ItemStack &tool) {
  if (!creative) {
    BlockLootOptions opts;
    opts.tool = &tool;
    world.dropBlockLoot(pos, state, opts);
    return;
  }
  if (state.getView("half", "lower") != "upper")
    return;
  const Pos bottomPos = pos.relative(Direction::Down);
  const BlockState bottomState = world.getBlock(bottomPos);
  if (bottomState.is(Blocks::PITCHER_CROP) &&
      bottomState.getView("half", "lower") == "lower") {
    world.setBlock(bottomPos, airState(), 35);
    world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, bottomPos,
                               bottomState);
  }
}

bool pitcherCropResolveLower(const World &world, Pos pos,
                             const BlockState &state, Pos &outPos,
                             BlockState &outState) {
  if (state.is(Blocks::PITCHER_CROP) &&
      state.getView("half", "lower") == "lower") {
    outPos = pos;
    outState = state;
    return true;
  }
  const Pos lowerPos = pos.relative(Direction::Down);
  const BlockState lowerState = world.getBlock(lowerPos);
  if (lowerState.is(Blocks::PITCHER_CROP) &&
      lowerState.getView("half", "lower") == "lower") {
    outPos = lowerPos;
    outState = lowerState;
    return true;
  }
  return false;
}

bool pitcherCropCanGrowTo(const World &world, Pos lowerPos,
                          const BlockState &lowerState, int newAge) {
  const int curAge = detail::parseIntProp(lowerState, "age", 4);
  if (curAge >= 4)
    return false;
  if (!cropSufficientLight(const_cast<World &>(world), lowerPos))
    return false;
  if (!detail::isInsideWorldY(world, lowerPos.y + 1))
    return false;
  if (newAge >= 3) {
    const BlockState above = world.getBlock(lowerPos.relative(Direction::Up));
    return above.isAir() || above.is(Blocks::PITCHER_CROP);
  }
  return true;
}

// ---- CocoaBlock ----
bool cocoaCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction dir = directionFromString(state.getView("facing", "north"));
  const BlockState support = world.getBlock(pos.relative(dir));
  return world.hasBlockTag(support, "minecraft:supports_cocoa").value_or(false);
}

BlockState cocoaUpdateShape(World &world, Pos pos, const BlockState &state,
                            Direction direction, Pos, const BlockState &) {
  const Direction facing = directionFromString(state.getView("facing", "north"));
  if (direction == facing && !cocoaCanSurvive(world, pos, state))
    return airState();
  return state;
}

std::optional<BlockState>
cocoaGetStateForPlacement(World &world, const Block &block,
                          const BlockPlaceContext &ctx) {
  const BlockState base = block.defaultState();
  // Matches CocoaBlock.getStateForPlacement (CocoaBlock.java:72-89) +
  // BlockPlaceContext.getNearestLookingDirections (BlockPlaceContext.java:69-88).
  for (Direction dir : detail::orderedPlacementDirections(ctx)) {
    if (dir != Direction::Up && dir != Direction::Down) {
      const BlockState candidate = base.with("facing", directionName(dir));
      if (cocoaCanSurvive(world, ctx.targetPos, candidate))
        return candidate;
    }
  }
  return std::nullopt;
}

// ---- AttachedStemBlock ----
template <const Block *FruitBlock, const Block *StemBlockPtr, const char *Tag>
BlockState attachedStemUpdateShape(World &world, Pos pos,
                                   const BlockState &state,
                                   Direction direction, Pos,
                                   const BlockState &neighbor) {
  const Direction facing = directionFromString(state.getView("facing", "north"));
  if (!neighbor.is(*FruitBlock) && direction == facing) {
    return StemBlockPtr->defaultState().with("age", "7");
  }
  return cropHasSupportTag(world, pos, Tag) ? state : airState();
}

// ---- FarmlandBlock / DirtPathBlock ----
void pushEntitiesUpFromReducedTop(World &world, Pos pos) {
  const Aabb overlapBox{static_cast<double>(pos.x),
                        static_cast<double>(pos.y) + 15.0 / 16.0,
                        static_cast<double>(pos.z),
                        static_cast<double>(pos.x) + 1.0,
                        static_cast<double>(pos.y) + 1.0,
                        static_cast<double>(pos.z) + 1.0};
  const double targetY = static_cast<double>(pos.y) + 1.0;
  for (Entity *entity : world.entitiesIn(overlapBox)) {
    if (!entity || entity->isRemoved() || entity->isSpectator())
      continue;
    const Aabb box = entity->boundingBox();
    if (box.intersects(overlapBox) &&
        box.minY >= static_cast<double>(pos.y) && entity->position.y < targetY) {
      const Vec3 prev = entity->position;
      entity->setPos(prev.x, targetY, prev.z);
      world.synchronizeEntityAfterMove(*entity, prev);
      // TODO(S3B-P1-6): Dispatch a relative teleport packet for ServerPlayer
      // (`ServerPlayer.teleportRelative`) once a player-teleport observer is
      // wired in `tuff_core` (`Block.pushEntitiesUp` / `FarmlandBlock.turnToDirt`).
    }
  }
}

void turnToDirt(Entity *sourceEntity, World &world, Pos pos) {
  pushEntitiesUpFromReducedTop(world, pos);
  const BlockState newState = Blocks::DIRT.defaultState();
  world.setBlock(pos, newState, 3);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(sourceEntity, newState));
}

bool farmlandCanSurvive(World &world, Pos pos, const BlockState &) {
  const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
  return !blocksMotion(aboveState) ||
         world.hasBlockTag(aboveState, "minecraft:maintains_farmland")
             .value_or(false);
}

BlockState farmlandUpdateShape(World &world, Pos pos, const BlockState &state,
                               Direction direction, Pos, const BlockState &) {
  if (direction == Direction::Up && !farmlandCanSurvive(world, pos, state))
    world.scheduleTick(pos, Blocks::FARMLAND, 1);
  return state;
}

std::optional<BlockState>
farmlandGetStateForPlacement(World &world, const Block &block,
                             const BlockPlaceContext &ctx) {
  const BlockState def = block.defaultState();
  return farmlandCanSurvive(world, ctx.targetPos, def)
             ? def
             : Blocks::DIRT.defaultState();
}

bool dirtPathCanSurvive(World &world, Pos pos, const BlockState &) {
  const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
  return !blocksMotion(aboveState) || aboveState.block().isFenceGate();
}

BlockState dirtPathUpdateShape(World &world, Pos pos, const BlockState &state,
                               Direction direction, Pos, const BlockState &) {
  if (direction == Direction::Up && !dirtPathCanSurvive(world, pos, state))
    world.scheduleTick(pos, Blocks::DIRT_PATH, 1);
  return state;
}

std::optional<BlockState>
dirtPathGetStateForPlacement(World &world, const Block &block,
                             const BlockPlaceContext &ctx) {
  const BlockState def = block.defaultState();
  if (!dirtPathCanSurvive(world, ctx.targetPos, def)) {
    pushEntitiesUpFromReducedTop(world, ctx.targetPos);
    return Blocks::DIRT.defaultState();
  }
  return def;
}

void farmlandFallOn(World &world, Pos pos, const BlockState &, Entity &entity,
                    double fallDistance) {
  const auto dims = entity.dimensions();
  if (world.random.nextFloat() < static_cast<float>(fallDistance - 0.5) &&
      entity.isLiving() &&
      (dynamic_cast<const ServerPlayer *>(&entity) != nullptr ||
       world.rules.mobGriefing) &&
      dims.width * dims.width * dims.height > 0.512f) {
    turnToDirt(&entity, world, pos);
  }
  entity.causeFallDamage(world, fallDistance, 1.0f, DamageKind::Fall);
}

void sweetBerryBushEntityInside(World &world, Pos, const BlockState &state,
                                Entity &entity, InsideBlockEffectApplier &,
                                bool) {
  if (!entity.isLiving() || entity.typeName() == "minecraft:fox" ||
      entity.typeName() == "minecraft:bee") {
    return;
  }
  entity.makeStuckInBlock(state, {0.8, 0.75, 0.8});
  if (detail::parseIntView(state.getView("age"), 0) != 0) {
    const double dx = entity.oldPosition.x - entity.position.x;
    const double dz = entity.oldPosition.z - entity.position.z;
    if (dx * dx + dz * dz > 0.0 &&
        (std::abs(dx) >= 0.003 || std::abs(dz) >= 0.003)) {
      entity.hurt(world, DamageKind::SweetBerryBush, 1.0f);
    }
  }
}

// ---------------------------------------------------------------------------
// tick 回调
// ---------------------------------------------------------------------------
void farmlandTick(World &world, Pos pos, const BlockState &state, Random &) {
  if (!farmlandCanSurvive(world, pos, state))
    turnToDirt(nullptr, world, pos);
}

void dirtPathTick(World &world, Pos pos, const BlockState &, Random &) {
  turnToDirt(nullptr, world, pos);
}

// ---------------------------------------------------------------------------
// randomTick 回调
// ---------------------------------------------------------------------------
RandomTickResult cocoaRandomTick(RandomTickAccess &level, Pos pos,
                                 const BlockState &state, Random &random) {
  if (random.nextInt(5) != 0)
    return RandomTickResult::Applied;
  const int age = detail::parseIntView(state.getView("age"), 2);
  if (age < 2)
    level.setBlock(pos, state.with("age", detail::intDigitView(age + 1)), 2);
  return RandomTickResult::Applied;
}

RandomTickResult sweetBerryBushRandomTick(RandomTickAccess &level, Pos pos,
                                          const BlockState &state,
                                          Random &random) {
  const int age = detail::parseIntView(state.getView("age"), 3);
  if (age >= 3 || random.nextInt(5) != 0)
    return RandomTickResult::Applied;
  const auto brightness =
      level.maxLocalRawBrightness(pos.relative(Direction::Up));
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness >= 9) {
    const BlockState grown = state.with("age", detail::intDigitView(age + 1));
    level.setBlock(pos, grown, 2);
    level.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(grown));
  }
  return RandomTickResult::Applied;
}

RandomTickResult netherWartRandomTick(RandomTickAccess &level, Pos pos,
                                      const BlockState &state, Random &random) {
  const int age = detail::parseIntView(state.getView("age"), 3);
  if (age < 3 && random.nextInt(10) == 0)
    level.setBlock(pos, state.with("age", detail::intDigitView(age + 1)), 2);
  return RandomTickResult::Applied;
}

bool farmlandIsNearWater(RandomTickAccess &level, Pos pos) {
  for (int x = pos.x - 4; x <= pos.x + 4; ++x) {
    for (int y = pos.y; y <= pos.y + 1; ++y) {
      for (int z = pos.z - 4; z <= pos.z + 4; ++z) {
        const auto water = level.isWaterFluid({x, y, z});
        if (water && *water)
          return true;
      }
    }
  }
  return false;
}

RandomTickResult farmlandRandomTick(RandomTickAccess &level, Pos pos,
                                    const BlockState &state, Random &) {
  const int moisture = detail::parseIntView(state.getView("moisture"), 0);
  if (farmlandIsNearWater(level, pos)) {
    if (moisture < 7)
      level.setBlock(pos, state.with("moisture", "7"), 2);
    return RandomTickResult::Applied;
  }
  const auto raining = level.isRainingAt(pos.relative(Direction::Up));
  if (!raining)
    return RandomTickResult::Unsupported;
  if (*raining) {
    if (moisture < 7)
      level.setBlock(pos, state.with("moisture", "7"), 2);
    return RandomTickResult::Applied;
  }
  if (moisture > 0) {
    level.setBlock(pos, state.with("moisture", detail::intDigitView(moisture - 1)),
                   2);
  } else {
    const auto maintains = level.hasBlockTag(
        level.getBlock(pos.relative(Direction::Up)),
        "minecraft:maintains_farmland");
    if (!maintains || !*maintains) {
      if (World *world = detail::tryWorldFromRandomTickAccess(level)) {
        turnToDirt(nullptr, *world, pos);
      } else {
        const BlockState newState = Blocks::DIRT.defaultState();
        level.setBlockAndUpdate(pos, newState);
        level.gameEvent(GameEventId::BlockChange, pos,
                        GameEventContext::of(newState));
      }
    }
  }
  return RandomTickResult::Applied;
}

template <class Level>
float cropGrowthSpeed(Level &level, Pos pos, const Block &crop) {
  float speed = 1.0f;
  const Pos below = pos.relative(Direction::Down);
  for (int xx = -1; xx <= 1; ++xx) {
    for (int zz = -1; zz <= 1; ++zz) {
      float blockSpeed = 0.0f;
      const BlockState s =
          level.getBlock({below.x + xx, below.y, below.z + zz});
      const auto grows = level.hasBlockTag(s, "minecraft:grows_crops");
      if (grows && *grows) {
        blockSpeed = 1.0f;
        if (detail::parseIntView(s.getView("moisture"), 0) > 0)
          blockSpeed = 3.0f;
      }
      if (xx != 0 || zz != 0)
        blockSpeed /= 4.0f;
      speed += blockSpeed;
    }
  }
  const Pos north = pos.relative(Direction::North);
  const Pos south = pos.relative(Direction::South);
  const Pos west = pos.relative(Direction::West);
  const Pos east = pos.relative(Direction::East);
  const bool horiz =
      level.getBlock(west).is(crop) || level.getBlock(east).is(crop);
  const bool vert =
      level.getBlock(north).is(crop) || level.getBlock(south).is(crop);
  if (horiz && vert) {
    speed /= 2.0f;
  } else {
    const bool diag =
        level.getBlock(west.relative(Direction::North)).is(crop) ||
        level.getBlock(east.relative(Direction::North)).is(crop) ||
        level.getBlock(east.relative(Direction::South)).is(crop) ||
        level.getBlock(west.relative(Direction::South)).is(crop);
    if (diag)
      speed /= 2.0f;
  }
  return speed;
}

RandomTickResult cropRandomTick(RandomTickAccess &level, Pos pos,
                                const BlockState &state, Random &random,
                                int maxAge, bool threeTickMod,
                                const Block *torchflowerDone = nullptr) {
  if (threeTickMod && random.nextInt(3) == 0)
    return RandomTickResult::Applied;
  const auto brightness = level.maxLocalRawBrightness(pos);
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness < 9)
    return RandomTickResult::Applied;
  const int age = detail::parseIntView(state.getView("age"), maxAge);
  if (age >= maxAge)
    return RandomTickResult::Applied;
  const float speed = cropGrowthSpeed(level, pos, state.block());
  if (random.nextInt(static_cast<int>(25.0f / speed) + 1) == 0) {
    const int nextAge = age + 1;
    const BlockState nextState =
        (torchflowerDone && nextAge == maxAge)
            ? torchflowerDone->defaultState()
            : state.with("age", detail::intDigitView(nextAge));
    level.setBlock(pos, nextState, 2);
  }
  return RandomTickResult::Applied;
}

RandomTickResult pitcherCropRandomTick(RandomTickAccess &level, Pos pos,
                                       const BlockState &state,
                                       Random &random) {
  const float speed = cropGrowthSpeed(level, pos, Blocks::PITCHER_CROP);
  if (random.nextInt(static_cast<int>(25.0f / speed) + 1) != 0)
    return RandomTickResult::Applied;
  const int age = detail::parseIntView(state.getView("age"), 4);
  if (age >= 4)
    return RandomTickResult::Applied;
  const auto brightness = level.maxLocalRawBrightness(pos);
  if (!brightness)
    return RandomTickResult::Unsupported;
  const int updatedAge = std::min(age + 1, 4);
  const Pos above = pos.relative(Direction::Up);
  const BlockState aboveState = level.getBlock(above);
  const bool canGrow =
      *brightness >= 8 && level.isInsideBuildHeight(above.y) &&
      (updatedAge < 3 || aboveState.isAir() ||
       aboveState.is(Blocks::PITCHER_CROP));
  if (canGrow) {
    const BlockState newLower =
        state.with("age", detail::intDigitView(updatedAge));
    level.setBlock(pos, newLower, 2);
    if (updatedAge >= 3)
      level.setBlock(above, newLower.with("half", "upper"), 3);
  }
  return RandomTickResult::Applied;
}

void stemSetBlockAndUpdate(RandomTickAccess &level, Pos pos,
                           const BlockState &state) {
  level.setBlockAndUpdate(pos, state);
}

void stemSetBlockAndUpdate(World &world, Pos pos, const BlockState &state) {
  world.setBlock(pos, state, 3);
}

template <class Level>
void stemGrowStep(Level &level, Pos pos, const BlockState &state,
                  Random &random, const Block &fruit, const Block &attachedStem,
                  std::string_view fruitSupportTag) {
  const float speed = cropGrowthSpeed(level, pos, state.block());
  if (random.nextInt(static_cast<int>(25.0f / speed) + 1) != 0)
    return;
  const int age = detail::parseIntView(state.getView("age"), 0);
  if (age < 7) {
    level.setBlock(pos, state.with("age", detail::intDigitView(age + 1)), 2);
    return;
  }
  const Direction dir =
      detail::kHorizontalDirections[static_cast<std::size_t>(random.nextInt(4))];
  const Pos rel = pos.relative(dir);
  const BlockState below = level.getBlock(rel.relative(Direction::Down));
  const auto canSupport = level.hasBlockTag(below, fruitSupportTag);
  if (level.getBlock(rel).isAir() && canSupport && *canSupport) {
    stemSetBlockAndUpdate(level, rel, fruit.defaultState());
    stemSetBlockAndUpdate(
        level, pos,
        attachedStem.defaultState().with("facing", directionName(dir)));
  }
}

RandomTickResult stemRandomTick(RandomTickAccess &level, Pos pos,
                                const BlockState &state, Random &random,
                                const Block &fruit, const Block &attachedStem,
                                std::string_view fruitSupportTag) {
  const auto brightness = level.maxLocalRawBrightness(pos);
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness < 9)
    return RandomTickResult::Applied;
  stemGrowStep(level, pos, state, random, fruit, attachedStem, fruitSupportTag);
  return RandomTickResult::Applied;
}

// ---------------------------------------------------------------------------
// BonemealableBlock 回调
// ---------------------------------------------------------------------------
template <int MaxAge>
bool cropIsValidBonemealTarget(const World &, Pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  return age >= 0 && age < MaxAge;
}

template <int MaxAge>
bool cropBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0 || age >= MaxAge)
    return false;
  const int bonus = MaxAge == 7 ? (2 + world.random.nextInt(4)) : 1;
  const int nextAge = std::min(MaxAge, age + bonus);
  world.setBlock(pos, state.with("age", std::to_string(nextAge)), 3);
  return true;
}

bool torchflowerIsValidBonemealTarget(const World &, Pos,
                                       const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  return age >= 0 && age < 2;
}

bool torchflowerBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0 || age >= 2)
    return false;
  const BlockState next = (age + 1 == 2) ? Blocks::TORCHFLOWER.defaultState()
                                         : state.with("age", "1");
  world.setBlock(pos, next, 2);
  return true;
}

bool pitcherCropIsValidBonemealTarget(const World &world, Pos pos,
                                       const BlockState &state) {
  Pos lowerPos{};
  BlockState lowerState;
  if (!pitcherCropResolveLower(world, pos, state, lowerPos, lowerState))
    return false;
  const int age = detail::parseIntProp(lowerState, "age", 4);
  return pitcherCropCanGrowTo(world, lowerPos, lowerState, age + 1);
}

bool pitcherCropBonemeal(World &world, Pos pos, const BlockState &state) {
  Pos lowerPos{};
  BlockState lowerState;
  if (!pitcherCropResolveLower(world, pos, state, lowerPos, lowerState))
    return false;
  const int curAge = detail::parseIntProp(lowerState, "age", 4);
  const int nextAge = std::min(curAge + 1, 4);
  if (!pitcherCropCanGrowTo(world, lowerPos, lowerState, nextAge))
    return false;
  const BlockState newLower = lowerState.with("age", std::to_string(nextAge));
  world.setBlock(lowerPos, newLower, 2);
  if (nextAge >= 3) {
    world.setBlock(lowerPos.relative(Direction::Up),
                   newLower.with("half", "upper"), 3);
  }
  return true;
}

bool stemIsValidBonemealTarget(const World &, Pos, const BlockState &state) {
  return detail::parseIntProp(state, "age", -1) != 7;
}

// `StemBlock.performBonemeal`（`StemBlock.java:124-132`）：推进至 7 时立即按
// `StemBlock.randomTick` 规则尝试生成对应果实与 `attached_*_stem`。
bool stemBonemealImpl(World &world, Pos pos, const BlockState &state,
                      const Block &fruit, const Block &attachedStem,
                      std::string_view fruitSupportTag) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0 || age >= 7)
    return false;
  const int nextAge = std::min(7, age + 2 + world.random.nextInt(4));
  const BlockState nextState = state.with("age", std::to_string(nextAge));
  world.setBlock(pos, nextState, 2);
  if (nextAge == 7) {
    if (const auto brightness = world.rawBrightness(pos);
        brightness && world.maxLocalRawBrightness(pos, 0) < 9) {
      return true;
    }
    stemGrowStep(world, pos, nextState, world.random, fruit, attachedStem,
                 fruitSupportTag);
  }
  return true;
}

bool pumpkinStemBonemeal(World &world, Pos pos, const BlockState &state) {
  return stemBonemealImpl(world, pos, state, Blocks::PUMPKIN,
                          Blocks::ATTACHED_PUMPKIN_STEM,
                          "minecraft:supports_pumpkin_stem_fruit");
}

bool melonStemBonemeal(World &world, Pos pos, const BlockState &state) {
  return stemBonemealImpl(world, pos, state, Blocks::MELON,
                          Blocks::ATTACHED_MELON_STEM,
                          "minecraft:supports_melon_stem_fruit");
}

bool sweetBerryBushIsValidBonemealTarget(const World &world, Pos pos,
                                         const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  return age >= 0 && age < 3 &&
         world.getBlock(pos.relative(Direction::Up)).isAir() &&
         detail::isInsideWorldY(world, pos.y + 1);
}

bool sweetBerryBushBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0)
    return false;
  world.setBlock(pos, state.with("age", std::to_string(std::min(3, age + 1))),
                 2);
  return true;
}

bool cocoaIsValidBonemealTarget(const World &, Pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  return age >= 0 && age < 2;
}

bool cocoaBonemeal(World &world, Pos pos, const BlockState &state) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0)
    return false;
  world.setBlock(pos, state.with("age", std::to_string(age + 1)), 2);
  return true;
}

// 对应 `SweetBerryBushBlock.useItemOn` + `useWithoutItem`（`SweetBerryBushBlock.java:100-128`）：
// 当 `age < 3` 且手持骨粉时让位给物品使用（`PASS` -> 返回 `false`）；否则在 `age > 1`
// 时从 `minecraft:harvest/sweet_berry_bush` 掉落甜浆果，播放采摘音效，重置 `age = 1` 并派发 `BlockChange`。
bool sweetBerryBushUseWithoutItem(World &world, Pos pos, const BlockState &state,
                                  const BlockUseContext &ctx) {
  const int age = detail::parseIntProp(state, "age", -1);
  if (age < 0)
    return false;
  if (age < 3 && ctx.heldItem && !ctx.heldItem->empty() &&
      ctx.heldItem->is(Items::BONE_MEAL)) {
    return false;
  }
  if (age <= 1)
    return false;
  if (const LootTable *table =
          world.lootTables().find("minecraft:harvest/sweet_berry_bush")) {
    LootParams params;
    params.world = &world;
    params.origin = Vec3{static_cast<double>(pos.x) + 0.5,
                         static_cast<double>(pos.y) + 0.5,
                         static_cast<double>(pos.z) + 0.5};
    params.blockState = state;
    params.thisEntity = ctx.sourceEntity;
    for (const ItemStack &drop : table->getRandomItems(params)) {
      if (!drop.empty())
        world.spawnItem(pos, drop);
    }
  }
  world.playSound("minecraft:block.sweet_berry_bush.pick_berries",
                  SoundSource::Blocks, pos, 1.0f,
                  0.8f + world.random.nextFloat() * 0.4f);
  const BlockState harvested = state.with("age", "1");
  world.setBlock(pos, harvested, 2);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity, harvested));
  return true;
}

} // namespace

namespace detail {

void bindCropAndStemBehaviours(Block &block, BlockBehaviours &b) {
  static constexpr BlockBehavioursBinderFn kBindCrop =
      [](Block &, BlockBehaviours &beh) {
        beh.updateShape = &cropUpdateShape;
      };
  static constexpr auto kEntries = std::to_array<BlockBehavioursEntry>({
      {&Blocks::WHEAT, kBindCrop},
      {&Blocks::CARROTS, kBindCrop},
      {&Blocks::POTATOES, kBindCrop},
      {&Blocks::BEETROOTS, kBindCrop},
      {&Blocks::TORCHFLOWER_CROP, kBindCrop},
      {&Blocks::PITCHER_CROP,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &pitcherCropUpdateShape;
       }},
      {&Blocks::COCOA,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &cocoaUpdateShape;
       }},
      {&Blocks::SWEET_BERRY_BUSH,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &cropTaggedUpdateShape<kTagVegetation>;
       }},
      {&Blocks::NETHER_WART,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &cropTaggedUpdateShape<kTagNetherWart>;
       }},
      {&Blocks::PUMPKIN_STEM,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &cropTaggedUpdateShape<kTagPumpkinStem>;
       }},
      {&Blocks::MELON_STEM,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &cropTaggedUpdateShape<kTagMelonStem>;
       }},
      {&Blocks::ATTACHED_PUMPKIN_STEM,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &attachedStemUpdateShape<
             &Blocks::PUMPKIN, &Blocks::PUMPKIN_STEM, kTagPumpkinStem>;
       }},
      {&Blocks::ATTACHED_MELON_STEM,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &attachedStemUpdateShape<
             &Blocks::MELON, &Blocks::MELON_STEM, kTagMelonStem>;
       }},
      {&Blocks::FARMLAND,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &farmlandUpdateShape;
         beh.tick = &farmlandTick;
       }},
      {&Blocks::DIRT_PATH,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &dirtPathUpdateShape;
         beh.tick = &dirtPathTick;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  (void)bindFromMap(kMap, block, b);
}

void bindCropAndStemRandomTick(Block &block, BlockBehaviours &b) {
  static constexpr std::array<BlockBehavioursEntry, 12> kEntries{{
      {&Blocks::COCOA,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &cocoaRandomTick;
       }},
      {&Blocks::SWEET_BERRY_BUSH,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &sweetBerryBushRandomTick;
       }},
      {&Blocks::NETHER_WART,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &netherWartRandomTick;
       }},
      {&Blocks::FARMLAND,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &farmlandRandomTick;
       }},
      {&Blocks::WHEAT,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return cropRandomTick(l, p, s, r, 7, false);
         };
       }},
      {&Blocks::CARROTS,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return cropRandomTick(l, p, s, r, 7, false);
         };
       }},
      {&Blocks::POTATOES,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return cropRandomTick(l, p, s, r, 7, false);
         };
       }},
      {&Blocks::BEETROOTS,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return cropRandomTick(l, p, s, r, 3, true);
         };
       }},
      {&Blocks::TORCHFLOWER_CROP,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return cropRandomTick(l, p, s, r, 2, true, &Blocks::TORCHFLOWER);
         };
       }},
      {&Blocks::PITCHER_CROP,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &pitcherCropRandomTick;
       }},
      {&Blocks::MELON_STEM,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return stemRandomTick(l, p, s, r, Blocks::MELON,
                                 Blocks::ATTACHED_MELON_STEM,
                                 "minecraft:supports_melon_stem_fruit");
         };
       }},
      {&Blocks::PUMPKIN_STEM,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return stemRandomTick(l, p, s, r, Blocks::PUMPKIN,
                                 Blocks::ATTACHED_PUMPKIN_STEM,
                                 "minecraft:supports_pumpkin_stem_fruit");
         };
       }},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  (void)bindFromMap(kMap, block, b);
}

void bindCropAndStemInteractions(Block &block, BlockInteractionBehaviours &i) {
  static constexpr BlockInteractionBinderFn kBindCrop7 =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.canSurvive = &cropCanSurvive;
        ib.getStateForPlacement = &cropGetStateForPlacement;
        ib.isValidBonemealTarget = &cropIsValidBonemealTarget<7>;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &cropBonemeal<7>;
      };
  static constexpr BlockInteractionBinderFn kBindPumpkinStem =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.canSurvive = &cropTaggedCanSurvive<kTagPumpkinStem>;
        ib.getStateForPlacement =
            &cropTaggedGetStateForPlacement<kTagPumpkinStem>;
        ib.isValidBonemealTarget = &stemIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &pumpkinStemBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindMelonStem =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.canSurvive = &cropTaggedCanSurvive<kTagMelonStem>;
        ib.getStateForPlacement =
            &cropTaggedGetStateForPlacement<kTagMelonStem>;
        ib.isValidBonemealTarget = &stemIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &melonStemBonemeal;
      };
  static constexpr auto kEntries = std::to_array<BlockInteractionEntry>({
      {&Blocks::WHEAT, kBindCrop7},
      {&Blocks::CARROTS, kBindCrop7},
      {&Blocks::POTATOES, kBindCrop7},
      {&Blocks::BEETROOTS,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &cropCanSurvive;
         ib.getStateForPlacement = &cropGetStateForPlacement;
         ib.isValidBonemealTarget = &cropIsValidBonemealTarget<3>;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &cropBonemeal<3>;
       }},
      {&Blocks::TORCHFLOWER_CROP,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &cropCanSurvive;
         ib.getStateForPlacement = &cropGetStateForPlacement;
         ib.isValidBonemealTarget = &torchflowerIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &torchflowerBonemeal;
       }},
      {&Blocks::PITCHER_CROP,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &pitcherCropCanSurvive;
         ib.getStateForPlacement = &pitcherCropGetStateForPlacement;
         ib.canBeReplaced = [](const BlockState &, const BlockPlaceContext &) {
           return false;
         };
         ib.playerWillDestroy = &pitcherCropPlayerWillDestroy;
         ib.isValidBonemealTarget = &pitcherCropIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &pitcherCropBonemeal;
       }},
      {&Blocks::PUMPKIN_STEM, kBindPumpkinStem},
      {&Blocks::MELON_STEM, kBindMelonStem},
      {&Blocks::ATTACHED_PUMPKIN_STEM,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &cropTaggedCanSurvive<kTagPumpkinStem>;
         ib.getStateForPlacement =
             &cropTaggedGetStateForPlacement<kTagPumpkinStem>;
       }},
      {&Blocks::ATTACHED_MELON_STEM,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &cropTaggedCanSurvive<kTagMelonStem>;
         ib.getStateForPlacement =
             &cropTaggedGetStateForPlacement<kTagMelonStem>;
       }},
      {&Blocks::NETHER_WART,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &cropTaggedCanSurvive<kTagNetherWart>;
         ib.getStateForPlacement =
             &cropTaggedGetStateForPlacement<kTagNetherWart>;
       }},
      {&Blocks::SWEET_BERRY_BUSH,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &cropTaggedCanSurvive<kTagVegetation>;
         ib.getStateForPlacement =
             &cropTaggedGetStateForPlacement<kTagVegetation>;
         ib.useWithoutItem = &sweetBerryBushUseWithoutItem;
         ib.isValidBonemealTarget = &sweetBerryBushIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &sweetBerryBushBonemeal;
       }},
      {&Blocks::COCOA,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &cocoaCanSurvive;
         ib.getStateForPlacement = &cocoaGetStateForPlacement;
         ib.isValidBonemealTarget = &cocoaIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &cocoaBonemeal;
       }},
      {&Blocks::FARMLAND,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &farmlandCanSurvive;
         ib.getStateForPlacement = &farmlandGetStateForPlacement;
       }},
      {&Blocks::DIRT_PATH,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &dirtPathCanSurvive;
         ib.getStateForPlacement = &dirtPathGetStateForPlacement;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockInteractionEntry>(kEntries));
  (void)bindFromMap(kMap, block, i);
}

void bindCropEntityBehaviours(Block &block, BlockEntityBehaviours &e) {
  if (&block == &Blocks::FARMLAND) {
    e.fallOn = &farmlandFallOn;
  } else if (&block == &Blocks::SWEET_BERRY_BUSH) {
    e.entityInside = &sweetBerryBushEntityInside;
  } else if (&block == &Blocks::WHEAT || &block == &Blocks::CARROTS ||
             &block == &Blocks::POTATOES || &block == &Blocks::BEETROOTS ||
             &block == &Blocks::TORCHFLOWER_CROP ||
             &block == &Blocks::PITCHER_CROP) {
    e.entityInside = &cropRavagerEntityInside;
  }
}

} // namespace detail
} // namespace tuff
