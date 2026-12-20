#pragma once
// 独立水生/冰雪/流体方块模拟模板核心（零 World / Entity / Loot / GameEvent / tuff_core 依赖）：
// 精确复刻 MC Java 26.1 `Sponge`、`WetSponge`、`BubbleColumn`、`Water` 气泡调度、
// `Coral*`（活/死珊瑚块/植物/扇/墙扇）、`Seagrass`/`TallSeagrass`、`Kelp`/`KelpPlant`、
// `SeaPickle`、`TurtleEgg`、`FrostedIce`、`BigDripleaf*`、`Frogspawn` 与通用 `LiquidBlock` 回调。
#include "parallel_hashmap/phmap.h"
#include "tuff/core/hash.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/fluid/fluid_flow_core.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>

namespace tuff::aquatic_sim {

inline constexpr std::array<Direction, 6> kAllDirections{
    Direction::Down,  Direction::Up,   Direction::North,
    Direction::South, Direction::West, Direction::East};

inline Direction dirOf(const BlockState &state,
                       Direction fallback = Direction::North) noexcept {
  if (state.isSchemaState()) {
    return static_cast<Direction>(
        facingOf(state, static_cast<Facing>(fallback)));
  }
  const std::string_view v = state.getView("facing");
  return v.empty() ? fallback : directionFromString(v);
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

// ---------------------------------------------------------------------------
// 纯珊瑚分类与活/死映射表（零 vanillaBlockTagContainsName 依赖）
// ---------------------------------------------------------------------------
inline bool isCoralBlockBlock(const Block &block) noexcept {
  return &block == &Blocks::TUBE_CORAL_BLOCK ||
         &block == &Blocks::BRAIN_CORAL_BLOCK ||
         &block == &Blocks::BUBBLE_CORAL_BLOCK ||
         &block == &Blocks::FIRE_CORAL_BLOCK ||
         &block == &Blocks::HORN_CORAL_BLOCK;
}

inline bool isCoralPlantBlock(const Block &block) noexcept {
  return &block == &Blocks::TUBE_CORAL || &block == &Blocks::BRAIN_CORAL ||
         &block == &Blocks::BUBBLE_CORAL || &block == &Blocks::FIRE_CORAL ||
         &block == &Blocks::HORN_CORAL;
}

inline bool isLiveCoralWallFan(const Block &block) noexcept {
  return &block == &Blocks::TUBE_CORAL_WALL_FAN ||
         &block == &Blocks::BRAIN_CORAL_WALL_FAN ||
         &block == &Blocks::BUBBLE_CORAL_WALL_FAN ||
         &block == &Blocks::FIRE_CORAL_WALL_FAN ||
         &block == &Blocks::HORN_CORAL_WALL_FAN;
}

inline bool isLiveCoralFan(const Block &block) noexcept {
  return &block == &Blocks::TUBE_CORAL_FAN ||
         &block == &Blocks::BRAIN_CORAL_FAN ||
         &block == &Blocks::BUBBLE_CORAL_FAN ||
         &block == &Blocks::FIRE_CORAL_FAN ||
         &block == &Blocks::HORN_CORAL_FAN;
}

inline bool isDeadCoralPlantBlock(const Block &block) noexcept {
  return &block == &Blocks::DEAD_TUBE_CORAL ||
         &block == &Blocks::DEAD_BRAIN_CORAL ||
         &block == &Blocks::DEAD_BUBBLE_CORAL ||
         &block == &Blocks::DEAD_FIRE_CORAL ||
         &block == &Blocks::DEAD_HORN_CORAL;
}

inline bool isDeadCoralBlockBlock(const Block &block) noexcept {
  return &block == &Blocks::DEAD_TUBE_CORAL_BLOCK ||
         &block == &Blocks::DEAD_BRAIN_CORAL_BLOCK ||
         &block == &Blocks::DEAD_BUBBLE_CORAL_BLOCK ||
         &block == &Blocks::DEAD_FIRE_CORAL_BLOCK ||
         &block == &Blocks::DEAD_HORN_CORAL_BLOCK;
}

struct CoralDeadPair {
  const Block *alive = nullptr;
  const Block *dead = nullptr;
};

inline constexpr std::array<CoralDeadPair, 20> kCoralAliveDeadPairs{{
    {&Blocks::TUBE_CORAL_BLOCK, &Blocks::DEAD_TUBE_CORAL_BLOCK},
    {&Blocks::BRAIN_CORAL_BLOCK, &Blocks::DEAD_BRAIN_CORAL_BLOCK},
    {&Blocks::BUBBLE_CORAL_BLOCK, &Blocks::DEAD_BUBBLE_CORAL_BLOCK},
    {&Blocks::FIRE_CORAL_BLOCK, &Blocks::DEAD_FIRE_CORAL_BLOCK},
    {&Blocks::HORN_CORAL_BLOCK, &Blocks::DEAD_HORN_CORAL_BLOCK},
    {&Blocks::TUBE_CORAL, &Blocks::DEAD_TUBE_CORAL},
    {&Blocks::BRAIN_CORAL, &Blocks::DEAD_BRAIN_CORAL},
    {&Blocks::BUBBLE_CORAL, &Blocks::DEAD_BUBBLE_CORAL},
    {&Blocks::FIRE_CORAL, &Blocks::DEAD_FIRE_CORAL},
    {&Blocks::HORN_CORAL, &Blocks::DEAD_HORN_CORAL},
    {&Blocks::TUBE_CORAL_FAN, &Blocks::DEAD_TUBE_CORAL_FAN},
    {&Blocks::BRAIN_CORAL_FAN, &Blocks::DEAD_BRAIN_CORAL_FAN},
    {&Blocks::BUBBLE_CORAL_FAN, &Blocks::DEAD_BUBBLE_CORAL_FAN},
    {&Blocks::FIRE_CORAL_FAN, &Blocks::DEAD_FIRE_CORAL_FAN},
    {&Blocks::HORN_CORAL_FAN, &Blocks::DEAD_HORN_CORAL_FAN},
    {&Blocks::TUBE_CORAL_WALL_FAN, &Blocks::DEAD_TUBE_CORAL_WALL_FAN},
    {&Blocks::BRAIN_CORAL_WALL_FAN, &Blocks::DEAD_BRAIN_CORAL_WALL_FAN},
    {&Blocks::BUBBLE_CORAL_WALL_FAN, &Blocks::DEAD_BUBBLE_CORAL_WALL_FAN},
    {&Blocks::FIRE_CORAL_WALL_FAN, &Blocks::DEAD_FIRE_CORAL_WALL_FAN},
    {&Blocks::HORN_CORAL_WALL_FAN, &Blocks::DEAD_HORN_CORAL_WALL_FAN},
}};

inline const Block *deadCoralVariant(const Block &alive) noexcept {
  for (const auto &entry : kCoralAliveDeadPairs) {
    if (entry.alive == &alive)
      return entry.dead;
  }
  return nullptr;
}

template <class W> struct AquaticWorldTraits;

template <class W>
inline bool coralPlantTypeCanSurviveT(W &world, Pos pos,
                                      const BlockState &state);

template <class W>
inline bool seaPickleCanSurviveT(W &world, Pos pos, const BlockState &);

template <class W> struct AquaticWorldTraits {
  static bool waterEvaporates(const W &w) noexcept {
    if constexpr (requires { w.waterEvaporates(); }) {
      return w.waterEvaporates();
    } else {
      return false;
    }
  }

  static void scheduleWaterTick(W &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                        Fluids::water().tickDelay());
  }

  static void scheduleLavaTick(W &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::lava()),
                        Fluids::lava().tickDelay());
  }

  static int blockBrightness(const W &w, Pos pos) noexcept {
    if constexpr (requires { w.blockBrightness(pos); }) {
      return w.blockBrightness(pos);
    } else {
      return 0;
    }
  }

  static int skyDarken(const W &w) noexcept {
    if constexpr (requires { w.skyDarken(); }) {
      return w.skyDarken();
    } else {
      return 0;
    }
  }

  static int localBrightnessForFrostedIce(W &w, Pos pos) noexcept {
    if constexpr (requires {
                    { w.rawBrightness(pos) } -> std::convertible_to<int>;
                  }) {
      return static_cast<int>(w.rawBrightness(pos));
    } else {
      return std::max(blockBrightness(w, pos), std::max(0, 15 - skyDarken(w)));
    }
  }

  static bool faceSturdy(W &w, Pos pos, const BlockState &state, Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdyT(w, pos, state, dir, type);
  }

  static VoxelShape collisionShape(W &w, Pos pos, const BlockState &state) {
    return tuff::collisionShapeT(w, pos, state);
  }

  static void playSound(W &, std::string_view, Pos, float, float) noexcept {}

  static void levelEvent(W &, int, Pos, int) noexcept {}

  static void levelEventBlockState(W &, int, Pos, const BlockState &) noexcept {
  }

  static void gameEventBlockChange(W &, Pos) noexcept {}

  static void gameEventBlockDestroy(W &, Pos, const BlockState &) noexcept {}

  static void dropBlockLoot(W &, Pos, const BlockState &) noexcept {}

  static void dropBlockLootForSponge(W &, Pos, const BlockState &) noexcept {}

  static void destroyBlockWithFluidFallback(W &w, Pos pos, bool) {
    const BlockState current = w.getBlock(pos);
    if (current.isAir())
      return;
    const FluidState fluidState = fluidStateOf(current);
    w.setBlock(pos, fluidState.getType().createLegacyBlock(fluidState), 3);
  }

  static void spawnBabyTurtle(W &, Pos, int) noexcept {}

  static void spawnTadpole(W &, Pos, double /*xOffset*/, double /*zOffset*/,
                           float /*yaw*/) noexcept {}

  static bool hasTag(const W &w, const BlockState &state,
                     BlockTag tag) noexcept {
    return w.hasTag(state, tag);
  }

  static bool hasBlockTag(const W &w, const BlockState &state,
                          std::string_view tagName) {
    if constexpr (requires { w.hasBlockTag(state, tagName); }) {
      if (const auto r = w.hasBlockTag(state, tagName))
        return *r;
    }
    if (tagName == "minecraft:enables_bubble_column_push_up")
      return state.is(Blocks::SOUL_SAND);
    if (tagName == "minecraft:enables_bubble_column_drag_down")
      return state.is(Blocks::MAGMA_BLOCK);
    if (tagName == "minecraft:cannot_support_seagrass")
      return state.is(Blocks::MAGMA_BLOCK);
    if (tagName == "minecraft:cannot_support_kelp")
      return state.is(Blocks::MAGMA_BLOCK);
    if (tagName == "minecraft:sand")
      return state.is(Blocks::SAND) || state.is(Blocks::RED_SAND) ||
             state.is(Blocks::SUSPICIOUS_SAND);
    if (tagName == "minecraft:supports_big_dripleaf")
      return state.is(Blocks::CLAY) || state.is(Blocks::COARSE_DIRT) ||
             state.is(Blocks::DIRT) || state.is(Blocks::FARMLAND) ||
             state.is(Blocks::GRASS_BLOCK) || state.is(Blocks::MOSS_BLOCK) ||
             state.is(Blocks::MUD) ||
             state.is(Blocks::MUDDY_MANGROVE_ROOTS) ||
             state.is(Blocks::MYCELIUM) || state.is(Blocks::PODZOL) ||
             state.is(Blocks::ROOTED_DIRT);
    return false;
  }

  static bool canSurvive(W &w, Pos pos, const BlockState &state) {
    const Block &b = state.block();
    if (isCoralPlantBlock(b) || isDeadCoralPlantBlock(b) || b.isCoralFan() ||
        b.isCoralWallFan()) {
      return coralPlantTypeCanSurviveT(w, pos, state);
    }
    if (b.is(Blocks::SEA_PICKLE)) {
      return seaPickleCanSurviveT(w, pos, state);
    }
    return true;
  }
};

// ---- LiquidBlock hooks ----
template <class W>
inline void liquidOnPlaceHookT(W &world, Pos p, const BlockState &state,
                               const BlockState &, bool) {
  fluid_sim::liquidOnPlaceT(world, p, state);
}

template <class W>
inline void liquidNeighborChangedHookT(W &world, Pos p, const BlockState &state,
                                       const BlockRef &, bool) {
  fluid_sim::liquidNeighborChangedT(world, p, state);
}

template <class W>
inline BlockState liquidUpdateShapeHookT(W &world, Pos p, const BlockState &state,
                                         Direction, Pos,
                                         const BlockState &neighbor) {
  fluid_sim::liquidUpdateShapeT(world, p, state, neighbor);
  return state;
}

// ---- BubbleColumn & WaterBlock bubble scheduling ----
inline bool bubbleColumnCanOccupy(const BlockState &occupyState) {
  if (occupyState.is(Blocks::BUBBLE_COLUMN))
    return true;
  const FluidState fluid = fluidStateOf(occupyState);
  return fluidHasTag(fluid.getType(), FluidTag::Water) &&
         isLiquidBlock(occupyState) && fluid.isSource() &&
         fluid.getAmount() >= 8;
}

template <class W>
inline void bubbleColumnUpdateColumnT(W &world, Pos occupyAt) {
  const BlockState occupyState = world.getBlock(occupyAt);
  if (!bubbleColumnCanOccupy(occupyState))
    return;
  const Pos belowPos = occupyAt.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  BlockState columnState;
  if (belowState.is(Blocks::BUBBLE_COLUMN)) {
    columnState = belowState;
  } else if (AquaticWorldTraits<W>::hasBlockTag(
                 world, belowState, "minecraft:enables_bubble_column_push_up")) {
    columnState = Blocks::BUBBLE_COLUMN.defaultState().with(PropertyKind::Drag,
                                                            std::uint8_t{0});
  } else if (AquaticWorldTraits<W>::hasBlockTag(
                 world, belowState,
                 "minecraft:enables_bubble_column_drag_down")) {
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

template <class W>
inline bool bubbleColumnCanSurviveT(W &world, Pos pos, const BlockState &) {
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  return below.is(Blocks::BUBBLE_COLUMN) ||
         AquaticWorldTraits<W>::hasBlockTag(
             world, below, "minecraft:enables_bubble_column_push_up") ||
         AquaticWorldTraits<W>::hasBlockTag(
             world, below, "minecraft:enables_bubble_column_drag_down");
}

template <class W>
inline BlockState bubbleColumnUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state,
                                           Direction direction, Pos,
                                           const BlockState &neighbor) {
  AquaticWorldTraits<W>::scheduleWaterTick(world, pos);
  if (!bubbleColumnCanSurviveT(world, pos, state) ||
      direction == Direction::Down ||
      (direction == Direction::Up && !neighbor.is(Blocks::BUBBLE_COLUMN) &&
       bubbleColumnCanOccupy(neighbor))) {
    world.scheduleTick(pos, Blocks::BUBBLE_COLUMN, 5);
  }
  return state;
}

template <class W>
inline void bubbleColumnTickT(W &world, Pos pos, const BlockState &) {
  bubbleColumnUpdateColumnT(world, pos);
}

inline bool waterShouldBubbleColumnOccupy(const BlockState &state) {
  const FluidState fs = fluidStateOf(state);
  return fluidHasTag(fs.getType(), FluidTag::Water) && fs.isSource() &&
         fs.isFull();
}

template <class W>
inline void waterTryScheduleBubbleColumnT(W &world, Pos pos,
                                          const BlockState &stateBelow) {
  if (AquaticWorldTraits<W>::hasBlockTag(
          world, stateBelow, "minecraft:enables_bubble_column_drag_down") ||
      AquaticWorldTraits<W>::hasBlockTag(
          world, stateBelow, "minecraft:enables_bubble_column_push_up")) {
    world.scheduleTick(pos, Blocks::WATER, 20);
  }
}

template <class W>
inline void waterOnPlaceWithBubbleT(W &world, Pos pos, const BlockState &state,
                                    const BlockState &, bool) {
  fluid_sim::liquidOnPlaceT(world, pos, state);
  if (waterShouldBubbleColumnOccupy(state)) {
    waterTryScheduleBubbleColumnT(world, pos,
                                  world.getBlock(pos.relative(Direction::Down)));
  }
}

template <class W>
inline void waterNeighborChangedWithBubbleT(W &world, Pos pos,
                                            const BlockState &state,
                                            const BlockRef &, bool) {
  fluid_sim::liquidNeighborChangedT(world, pos, state);
  if (waterShouldBubbleColumnOccupy(state)) {
    waterTryScheduleBubbleColumnT(world, pos,
                                  world.getBlock(pos.relative(Direction::Down)));
  }
}

template <class W>
inline BlockState waterUpdateShapeWithBubbleT(W &world, Pos pos,
                                              const BlockState &state,
                                              Direction direction, Pos,
                                              const BlockState &neighbor) {
  fluid_sim::liquidUpdateShapeT(world, pos, state, neighbor);
  if (direction == Direction::Down && waterShouldBubbleColumnOccupy(state))
    waterTryScheduleBubbleColumnT(world, pos, neighbor);
  return state;
}

template <class W>
inline void waterTickWithBubbleT(W &world, Pos pos, const BlockState &state) {
  if (waterShouldBubbleColumnOccupy(state))
    bubbleColumnUpdateColumnT(world, pos);
}

// ---- FrostedIceBlock ----
template <class W>
inline bool frostedIceFewerNeighborsThanT(W &world, Pos p, int limit) {
  int count = 0;
  for (Direction d : kAllDirections) {
    if (world.getBlock(p.relative(d)).is(Blocks::FROSTED_ICE)) {
      if (++count >= limit)
        return false;
    }
  }
  return true;
}

template <class W> inline void frostedIceMeltT(W &world, Pos p) {
  if (AquaticWorldTraits<W>::waterEvaporates(world)) {
    world.removeBlock(p, false);
  } else {
    world.setBlock(p, Blocks::WATER.defaultState(), 3);
    world.neighborChanged(p, Blocks::WATER);
  }
}

template <class W>
inline bool frostedIceSlightlyMeltT(W &world, Pos p, const BlockState &state) {
  const int age = propertyValue(state, PropertyKind::Age, 0);
  if (age < 3) {
    world.setBlock(
        p, state.with(PropertyKind::Age, static_cast<std::uint8_t>(age + 1)),
        2);
    return false;
  }
  frostedIceMeltT(world, p);
  return true;
}

template <class W>
inline void frostedIceOnPlaceT(W &world, Pos p, const BlockState &state,
                               const BlockState &, bool) {
  world.scheduleTick(p, state.block(), 60 + world.random.nextInt(61));
}

template <class W>
inline void frostedIceTickT(W &world, Pos p, const BlockState &state) {
  if (world.random.nextInt(3) == 0 ||
      frostedIceFewerNeighborsThanT(world, p, 4)) {
    const int age = propertyValue(state, PropertyKind::Age, 0);
    const int brightness =
        AquaticWorldTraits<W>::localBrightnessForFrostedIce(world, p);
    if (brightness > 11 - age - lightPropertiesOf(state).dampening &&
        frostedIceSlightlyMeltT(world, p, state)) {
      for (Direction d : kAllDirections) {
        const Pos np = p.relative(d);
        const BlockState neighbor = world.getBlock(np);
        if (neighbor.is(Blocks::FROSTED_ICE) &&
            !frostedIceSlightlyMeltT(world, np, neighbor)) {
          world.scheduleTick(np, neighbor.block(),
                             20 + world.random.nextInt(21));
        }
      }
      return;
    }
  }
  world.scheduleTick(p, state.block(), 20 + world.random.nextInt(21));
}

template <class W>
inline void frostedIceNeighborChangedT(W &world, Pos p, const BlockState &state,
                                       const BlockRef &source, bool) {
  if (source.block() == &Blocks::FROSTED_ICE &&
      frostedIceFewerNeighborsThanT(world, p, 2)) {
    (void)state;
    frostedIceMeltT(world, p);
  }
}

// ---- Seagrass / TallSeagrass ----
template <class W>
inline BlockState seagrassUpdateShapeT(W &world, Pos p, const BlockState &state,
                                       Direction, Pos, const BlockState &) {
  const Pos below = p.relative(Direction::Down);
  const BlockState support = world.getBlock(below);
  const bool survives =
      AquaticWorldTraits<W>::faceSturdy(world, below, support, Direction::Up) &&
      !AquaticWorldTraits<W>::hasTag(world, support,
                                     BlockTag::CannotSupportSeagrass);
  if (!survives)
    return airState();
  AquaticWorldTraits<W>::scheduleWaterTick(world, p);
  return state;
}

template <class W>
inline BlockState tallSeagrassUpdateShapeT(W &world, Pos p,
                                           const BlockState &state,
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
      lower ? AquaticWorldTraits<W>::faceSturdy(world, below, support,
                                                Direction::Up) &&
                  !AquaticWorldTraits<W>::hasTag(
                      world, support, BlockTag::CannotSupportSeagrass)
            : support.is(Blocks::TALL_SEAGRASS) &&
                  support.getView("half") == "lower";
  return survives ? state : airState();
}

// ---- Kelp / KelpPlant ----
template <class W>
inline bool kelpCanAttachT(W &world, const BlockState &attachedToState) {
  return !AquaticWorldTraits<W>::hasBlockTag(
      world, attachedToState, "minecraft:cannot_support_kelp");
}

template <class W>
inline bool kelpCanSurviveT(W &world, Pos pos, const BlockState &) {
  const Pos attachedToPos = pos.relative(Direction::Down);
  const BlockState attachedToState = world.getBlock(attachedToPos);
  if (!kelpCanAttachT(world, attachedToState))
    return false;
  return attachedToState.is(Blocks::KELP) ||
         attachedToState.is(Blocks::KELP_PLANT) ||
         AquaticWorldTraits<W>::faceSturdy(world, attachedToPos,
                                           attachedToState, Direction::Up,
                                           SupportType::Full);
}

template <class W>
inline void kelpTickT(W &world, Pos pos, const BlockState &state) {
  if (!kelpCanSurviveT(world, pos, state))
    AquaticWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, true);
}

template <class W>
inline BlockState kelpHeadUpdateShapeT(W &world, Pos pos,
                                       const BlockState &state,
                                       Direction direction, Pos,
                                       const BlockState &neighbor) {
  if (direction == Direction::Down) {
    if (!kelpCanSurviveT(world, pos, state)) {
      world.scheduleTick(pos, state.block(), 1);
    } else {
      const BlockState fwd = world.getBlock(pos.relative(Direction::Up));
      if (fwd.is(Blocks::KELP) || fwd.is(Blocks::KELP_PLANT))
        return Blocks::KELP_PLANT.defaultState();
    }
  }
  if (direction != Direction::Up ||
      (!neighbor.is(Blocks::KELP) && !neighbor.is(Blocks::KELP_PLANT))) {
    AquaticWorldTraits<W>::scheduleWaterTick(world, pos);
    return state;
  }
  return Blocks::KELP_PLANT.defaultState();
}

template <class W>
inline BlockState kelpBodyUpdateShapeT(W &world, Pos pos,
                                       const BlockState &state,
                                       Direction direction, Pos,
                                       const BlockState &neighbor) {
  if (direction == Direction::Down && !kelpCanSurviveT(world, pos, state)) {
    world.scheduleTick(pos, state.block(), 1);
  }
  if (direction == Direction::Up && !neighbor.is(Blocks::KELP_PLANT) &&
      !neighbor.is(Blocks::KELP)) {
    return Blocks::KELP.defaultState().with(
        "age", std::to_string(world.random.nextInt(25)));
  }
  AquaticWorldTraits<W>::scheduleWaterTick(world, pos);
  return state;
}

// ---- SeaPickleBlock ----
template <class W>
inline bool seaPickleCanSurviveT(W &world, Pos pos, const BlockState &) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  if (AquaticWorldTraits<W>::faceSturdy(world, belowPos, belowState,
                                        Direction::Up, SupportType::Full))
    return true;
  for (const auto &b :
       AquaticWorldTraits<W>::collisionShape(world, belowPos, belowState)) {
    if (b.y0 < 16.0 && b.y1 >= 16.0 && b.x1 > b.x0 && b.z1 > b.z0)
      return true;
  }
  return false;
}

template <class W>
inline BlockState seaPickleUpdateShapeT(W &world, Pos pos,
                                        const BlockState &state, Direction, Pos,
                                        const BlockState &) {
  if (!seaPickleCanSurviveT(world, pos, state))
    return airState();
  if (state.getView("waterlogged", "false") == "true")
    AquaticWorldTraits<W>::scheduleWaterTick(world, pos);
  return state;
}

// ---- Coral classification, survival & ticks ----
template <class W>
inline bool coralPlantTypeCanSurviveT(W &world, Pos pos,
                                      const BlockState &state) {
  const Direction facing = state.block().isCoralWallFan()
                               ? aquatic_sim::dirOf(state, Direction::North)
                               : Direction::Up;
  const Pos support = pos.relative(opposite(facing));
  return AquaticWorldTraits<W>::faceSturdy(world, support,
                                           world.getBlock(support), facing);
}

template <class W> inline bool coralScanForWaterT(W &world, Pos pos) {
  for (Direction d : kAllDirections) {
    if (fluidHasTag(fluidStateOf(world.getBlock(pos.relative(d))).getType(),
                    FluidTag::Water))
      return true;
  }
  return false;
}

template <class W>
inline bool coralPlantScanForWaterT(W &world, Pos pos,
                                    const BlockState &state) {
  if (waterloggedOf(state))
    return true;
  return coralScanForWaterT(world, pos);
}

template <class W>
inline void coralBlockTickT(W &world, Pos pos, const BlockState &state) {
  if (coralScanForWaterT(world, pos))
    return;
  if (const Block *dead = deadCoralVariant(state.block()))
    world.setBlock(pos, dead->defaultState(), 2);
}

template <class W>
inline void coralPlantOrFanTickBodyT(W &world, Pos pos,
                                     const BlockState &state) {
  if (coralPlantScanForWaterT(world, pos, state))
    return;
  const Block *dead = deadCoralVariant(state.block());
  if (!dead)
    return;
  world.setBlock(
      pos,
      dead->defaultState().with(PropertyKind::Waterlogged, std::uint8_t{0}), 2);
}

template <class W>
inline void coralPlantTickT(W &world, Pos pos, const BlockState &state) {
  coralPlantOrFanTickBodyT(world, pos, state);
}

template <class W>
inline void coralFanTickT(W &world, Pos pos, const BlockState &state) {
  coralPlantOrFanTickBodyT(world, pos, state);
}

template <class W>
inline void coralWallFanTickT(W &world, Pos pos, const BlockState &state) {
  if (coralPlantScanForWaterT(world, pos, state))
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

template <class W>
inline void tryScheduleCoralDieTickT(W &world, Pos pos,
                                      const BlockState &state) {
  if (!coralPlantScanForWaterT(world, pos, state))
    world.scheduleTick(pos, state.block(), 60 + world.random.nextInt(40));
}

template <class W>
inline void liveCoralPlantTypeOnPlaceT(W &world, Pos pos,
                                       const BlockState &state,
                                       const BlockState &, bool) {
  tryScheduleCoralDieTickT(world, pos, state);
}

template <class W>
inline BlockState coralBlockUpdateShapeT(W &world, Pos pos,
                                         const BlockState &state, Direction,
                                         Pos, const BlockState &) {
  if (!coralScanForWaterT(world, pos))
    world.scheduleTick(pos, state.block(), 60 + world.random.nextInt(40));
  return state;
}

template <class W>
inline BlockState coralPlantTypeUpdateShapeT(W &world, Pos pos,
                                             const BlockState &state,
                                             Direction direction, Pos,
                                             const BlockState &) {
  const Direction supportDirection =
      state.block().isCoralWallFan()
          ? opposite(aquatic_sim::dirOf(state, Direction::North))
          : Direction::Down;
  if (direction == supportDirection &&
      !coralPlantTypeCanSurviveT(world, pos, state)) {
    return airState();
  }
  if (waterloggedOf(state))
    AquaticWorldTraits<W>::scheduleWaterTick(world, pos);
  if (AquaticWorldTraits<W>::hasTag(world, state, BlockTag::Corals) ||
      AquaticWorldTraits<W>::hasTag(world, state, BlockTag::WallCorals))
    tryScheduleCoralDieTickT(world, pos, state);
  return state;
}

// ---- SpongeBlock & WetSpongeBlock ----
template <class W>
inline bool spongeRemoveWaterBreadthFirstSearchT(W &world, Pos startPos) {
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
          if (!AquaticWorldTraits<W>::canSurvive(world, node.pos, state)) {
            AquaticWorldTraits<W>::destroyBlockWithFluidFallback(world,
                                                                 node.pos, true);
          }
          accept = true;
        } else if (state.is(Blocks::KELP) || state.is(Blocks::KELP_PLANT) ||
                   state.is(Blocks::SEAGRASS) ||
                   state.is(Blocks::TALL_SEAGRASS)) {
          AquaticWorldTraits<W>::dropBlockLootForSponge(world, node.pos, state);
          world.setBlock(node.pos, airState(), 3);
          accept = true;
        }
      }
    }

    if (accept) {
      if (++count >= 65)
        return count > 1;
      if (node.depth < 6) {
        for (Direction dir : kAllDirections) {
          queue.push_back({node.pos.relative(dir), node.depth + 1});
        }
      }
    }
  }
  return count > 1;
}

template <class W> inline void spongeTryAbsorbWaterT(W &world, Pos pos) {
  if (spongeRemoveWaterBreadthFirstSearchT(world, pos)) {
    world.setBlock(pos, Blocks::WET_SPONGE.defaultState(), 2);
    AquaticWorldTraits<W>::playSound(world, "minecraft:block.sponge.absorb",
                                     pos, 1.0f, 1.0f);
  }
}

template <class W>
inline void spongeOnPlaceT(W &world, Pos pos, const BlockState &state,
                           const BlockState &oldState, bool) {
  if (!oldState.is(state.block()))
    spongeTryAbsorbWaterT(world, pos);
}

template <class W>
inline void spongeNeighborChangedT(W &world, Pos pos, const BlockState &,
                                   const BlockRef &, bool) {
  spongeTryAbsorbWaterT(world, pos);
}

template <class W>
inline void wetSpongeOnPlaceT(W &world, Pos pos, const BlockState &,
                              const BlockState &, bool) {
  if (AquaticWorldTraits<W>::waterEvaporates(world)) {
    world.setBlock(pos, Blocks::SPONGE.defaultState(), 3);
    AquaticWorldTraits<W>::levelEvent(world, 2009 /* PARTICLES_WATER_EVAPORATING */,
                                      pos, 0);
    AquaticWorldTraits<W>::playSound(
        world, "minecraft:block.wet_sponge.dries", pos, 1.0f,
        (1.0f + world.random.nextFloat() * 0.2f) * 0.7f);
  }
}

// ---- TurtleEggBlock ----
template <class W> inline bool turtleEggOnSandT(const W &world, Pos pos) {
  return AquaticWorldTraits<W>::hasBlockTag(
      world, world.getBlock(pos.relative(Direction::Down)), "minecraft:sand");
}

template <class W>
inline void turtleEggOnPlaceT(W &world, Pos pos, const BlockState &,
                              const BlockState &, bool) {
  if (turtleEggOnSandT(world, pos)) {
    AquaticWorldTraits<W>::levelEvent(
        world, 2012 /* PARTICLES_TURTLE_EGG_PLACEMENT */, pos, 15);
  }
}

// ---- BigDripleaf / BigDripleafStem ----
inline int bigDripleafTiltDelay(int tilt) noexcept {
  if (tilt == 1 || tilt == 2)
    return 10;
  if (tilt == 3)
    return 100;
  return -1;
}

inline float dripleafTiltPitch(Pos pos, std::int64_t gameTime) noexcept {
  std::uint64_t x =
      static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) |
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

template <class W>
inline void bigDripleafSetTiltT(W &world, Pos pos, const BlockState &state,
                                int tilt) {
  const int previousTilt =
      static_cast<int>(propertyValue(state, PropertyKind::Tilt, 0));
  world.setBlock(
      pos, state.with(PropertyKind::Tilt, static_cast<std::uint8_t>(tilt)), 2);
  if (tilt != 1 && tilt != previousTilt) {
    AquaticWorldTraits<W>::gameEventBlockChange(world, pos);
  }
  if (tilt == 0 && previousTilt != 0) {
    AquaticWorldTraits<W>::playSound(
        world, "minecraft:block.big_dripleaf.tilt_up", pos, 1.0f,
        dripleafTiltPitch(pos, world.gameTime()));
  } else if (tilt == 2 || tilt == 3) {
    AquaticWorldTraits<W>::playSound(
        world, "minecraft:block.big_dripleaf.tilt_down", pos, 1.0f,
        dripleafTiltPitch(pos, world.gameTime()));
  }
}

template <class W>
inline void bigDripleafResetTiltT(W &world, Pos pos, const BlockState &state) {
  const int previousTilt =
      static_cast<int>(propertyValue(state, PropertyKind::Tilt, 0));
  world.setBlock(pos, state.with(PropertyKind::Tilt, std::uint8_t{0}), 2);
  if (previousTilt != 0) {
    AquaticWorldTraits<W>::gameEventBlockChange(world, pos);
    const float pitch = 0.8f + world.random.nextFloat() * 0.4f;
    AquaticWorldTraits<W>::playSound(
        world, "minecraft:block.big_dripleaf.tilt_up", pos, 1.0f, pitch);
  }
}

template <class W>
inline bool bigDripleafCanSurviveT(W &world, Pos pos, const BlockState &) {
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  return below.is(Blocks::BIG_DRIPLEAF) ||
         below.is(Blocks::BIG_DRIPLEAF_STEM) ||
         AquaticWorldTraits<W>::hasBlockTag(
             world, below, "minecraft:supports_big_dripleaf");
}

template <class W>
inline BlockState bigDripleafUpdateShapeT(W &world, Pos pos,
                                          const BlockState &state,
                                          Direction direction, Pos,
                                          const BlockState &neighbor) {
  if (direction == Direction::Down && !bigDripleafCanSurviveT(world, pos, state))
    return airState();
  if (waterloggedOf(state))
    AquaticWorldTraits<W>::scheduleWaterTick(world, pos);
  if (direction == Direction::Up && neighbor.is(Blocks::BIG_DRIPLEAF)) {
    return Blocks::BIG_DRIPLEAF_STEM.defaultState()
        .with("waterlogged", waterloggedOf(state) ? "true" : "false")
        .with("facing", state.getView("facing"));
  }
  return state;
}

template <class W>
inline void bigDripleafNeighborChangedT(W &world, Pos pos,
                                        const BlockState &state,
                                        const BlockRef &, bool) {
  if (world.hasNeighborSignal(pos))
    bigDripleafResetTiltT(world, pos, state);
}

template <class W>
inline void bigDripleafTickT(W &world, Pos pos, const BlockState &state) {
  if (world.hasNeighborSignal(pos)) {
    bigDripleafSetTiltT(world, pos, state, 0);
    return;
  }
  const int tilt =
      static_cast<int>(propertyValue(state, PropertyKind::Tilt, 0));
  if (tilt == 1 || tilt == 2) {
    const int next = tilt + 1;
    bigDripleafSetTiltT(world, pos, state, next);
    const int delay = bigDripleafTiltDelay(next);
    if (delay != -1)
      world.scheduleTick(pos, state.block(), delay);
  } else if (tilt == 3) {
    bigDripleafSetTiltT(world, pos, state, 0);
  }
}

template <class W> inline bool bigDripleafStemCanSurviveT(W &world, Pos pos) {
  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
  const bool belowOk =
      belowState.is(Blocks::BIG_DRIPLEAF_STEM) ||
      AquaticWorldTraits<W>::hasBlockTag(
          world, belowState, "minecraft:supports_big_dripleaf");
  const bool aboveOk = aboveState.is(Blocks::BIG_DRIPLEAF_STEM) ||
                       aboveState.is(Blocks::BIG_DRIPLEAF);
  return belowOk && aboveOk;
}

template <class W>
inline BlockState bigDripleafStemUpdateShapeT(W &world, Pos pos,
                                              const BlockState &state,
                                              Direction direction, Pos,
                                              const BlockState &) {
  if ((direction == Direction::Down || direction == Direction::Up) &&
      !bigDripleafStemCanSurviveT(world, pos)) {
    world.scheduleTick(pos, state.block(), 1);
  }
  if (waterloggedOf(state))
    AquaticWorldTraits<W>::scheduleWaterTick(world, pos);
  return state;
}

template <class W>
inline void bigDripleafStemTickT(W &world, Pos pos, const BlockState &) {
  if (!bigDripleafStemCanSurviveT(world, pos))
    AquaticWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, true);
}

// ---- FrogspawnBlock ----
template <class W> inline bool frogspawnMayPlaceOnT(W &world, Pos pos) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  const FluidState belowFluid = fluidStateOf(belowState);
  const bool supported =
      belowFluid.isSourceOfType(Fluids::water()) ||
      AquaticWorldTraits<W>::hasBlockTag(world, belowState,
                                         "minecraft:supports_frogspawn");
  return supported && fluidStateOf(world.getBlock(pos)).isEmpty();
}

template <class W>
inline void frogspawnOnPlaceT(W &world, Pos pos, const BlockState &state,
                              const BlockState &, bool) {
  const int delay = 3600 + world.random.nextInt(12000 - 3600);
  world.scheduleTick(pos, state.block(), delay);
}

template <class W>
inline BlockState frogspawnUpdateShapeT(W &world, Pos pos,
                                        const BlockState &state, Direction, Pos,
                                        const BlockState &) {
  return frogspawnMayPlaceOnT(world, pos) ? state : airState();
}

template <class W>
inline void frogspawnTickT(W &world, Pos pos, const BlockState &) {
  if (!frogspawnMayPlaceOnT(world, pos)) {
    AquaticWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, false);
    return;
  }
  AquaticWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, false);
  AquaticWorldTraits<W>::playSound(world, "minecraft:block.frogspawn.hatch",
                                   pos, 1.0f, 1.0f);
  const int tadpoleAmount = 2 + world.random.nextInt(4);
  for (int i = 1; i <= tadpoleAmount; ++i) {
    const double xOffset =
        std::clamp(world.random.nextDouble(), static_cast<double>(0.2f),
                   0.7999999970197678);
    const double zOffset =
        std::clamp(world.random.nextDouble(), static_cast<double>(0.2f),
                   0.7999999970197678);
    const float yaw = static_cast<float>(1 + world.random.nextInt(360));
    AquaticWorldTraits<W>::spawnTadpole(world, pos, xOffset, zOffset, yaw);
  }
}

} // namespace tuff::aquatic_sim
