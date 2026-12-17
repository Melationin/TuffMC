#pragma once
// 独立生长植物模拟模板核心（零 World / Entity / GameEvent / Loot /
// RandomTickAccess / tuff_core 依赖）：
// 覆盖 `ChorusPlant`、`ChorusFlower`、`Kelp`、`CaveVines`、`WeepingVines`、
// `TwistingVines`、`Vine`、`BambooStalk`、`BambooSapling`、`Cactus`、`SugarCane` 与 `SeaPickle`。
#include "tuff/simulation/blocks/aquatic_core.hpp"
#include "tuff/simulation/blocks/plant_common.hpp"

#include <string>
#include <string_view>

namespace tuff::plant_sim {

// ---- ChorusPlantBlock & ChorusFlowerBlock ----
template <class W>
inline bool chorusPlantCanSurviveT(W &world, Pos pos) {
  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  const bool blockAboveOrBelow =
      !world.getBlock(pos.relative(Direction::Up)).isAir() &&
      !belowState.isAir();
  for (Direction d : kHorizontalDirections) {
    const Pos neighborPos = pos.relative(d);
    const BlockState neighborState = world.getBlock(neighborPos);
    if (neighborState.is(Blocks::CHORUS_PLANT)) {
      if (blockAboveOrBelow)
        return false;
      const BlockState below =
          world.getBlock(neighborPos.relative(Direction::Down));
      if (below.is(Blocks::CHORUS_PLANT) ||
          PlantWorldTraits<W>::hasBlockTag(
              world, below, "minecraft:supports_chorus_plant")) {
        return true;
      }
    }
  }
  return belowState.is(Blocks::CHORUS_PLANT) ||
         PlantWorldTraits<W>::hasBlockTag(
             world, belowState, "minecraft:supports_chorus_plant");
}

template <class W>
inline bool chorusPlantCanSurviveFnT(W &world, Pos pos, const BlockState &) {
  return chorusPlantCanSurviveT(world, pos);
}

template <class W>
inline BlockState chorusPlantUpdateShapeT(W &world, Pos p,
                                          const BlockState &state,
                                          Direction dirToNeighbor, Pos,
                                          const BlockState &neighborState) {
  if (!chorusPlantCanSurviveT(world, p)) {
    world.scheduleTick(p, Blocks::CHORUS_PLANT.name(), 1);
    return state;
  }
  const bool connect =
      neighborState.is(Blocks::CHORUS_PLANT) ||
      neighborState.is(Blocks::CHORUS_FLOWER) ||
      (dirToNeighbor == Direction::Down &&
       PlantWorldTraits<W>::hasBlockTag(
           world, neighborState, "minecraft:supports_chorus_plant"));
  const std::string_view propName = tuff::directionNameView(dirToNeighbor);
  return state.hasProperty(propName)
             ? state.with(propName, connect ? "true" : "false")
             : state;
}

template <class W>
inline void chorusPlantTickT(W &world, Pos pos, const BlockState &) {
  if (!chorusPlantCanSurviveT(world, pos)) {
    PlantWorldTraits<W>::dropBlockLoot(world, pos, world.getBlock(pos));
    PlantWorldTraits<W>::removeBlock(world, pos, false);
  }
}

template <class W>
inline bool chorusFlowerCanSurviveT(W &world, Pos pos, const BlockState &) {
  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  if (belowState.is(Blocks::CHORUS_PLANT) ||
      PlantWorldTraits<W>::hasBlockTag(
          world, belowState, "minecraft:supports_chorus_flower")) {
    return true;
  }
  if (!belowState.isAir())
    return false;
  bool oneNeighbor = false;
  for (Direction dir : kHorizontalDirections) {
    const BlockState neighbor = world.getBlock(pos.relative(dir));
    if (neighbor.is(Blocks::CHORUS_PLANT)) {
      if (oneNeighbor)
        return false;
      oneNeighbor = true;
    } else if (!neighbor.isAir()) {
      return false;
    }
  }
  return oneNeighbor;
}

template <class W>
inline BlockState chorusFlowerUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state,
                                           Direction direction, Pos,
                                           const BlockState &) {
  if (direction != Direction::Up &&
      !chorusFlowerCanSurviveT(world, pos, state)) {
    world.scheduleTick(pos, Blocks::CHORUS_FLOWER, 1);
  }
  return state;
}

template <class W>
inline void chorusFlowerTickT(W &world, Pos pos, const BlockState &state) {
  if (!chorusFlowerCanSurviveT(world, pos, state))
    PlantWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, true);
}

// ---- GrowingPlantBlock (Kelp / CaveVines / WeepingVines / TwistingVines) ----
struct GrowingPlantSpec {
  const Block *head;
  const Block *body;
  Direction growthDir;
  bool scheduleFluidTicks;
  bool requireFullWater;
  bool hasBerries;
  bool checkCannotSupportKelp;
};

inline constexpr GrowingPlantSpec kKelpSpec{
    &Blocks::KELP, &Blocks::KELP_PLANT, Direction::Up, true, true, false, true};
inline constexpr GrowingPlantSpec kCaveVinesSpec{
    &Blocks::CAVE_VINES, &Blocks::CAVE_VINES_PLANT, Direction::Down, false,
    false, true, false};
inline constexpr GrowingPlantSpec kWeepingVinesSpec{
    &Blocks::WEEPING_VINES, &Blocks::WEEPING_VINES_PLANT, Direction::Down,
    false, false, false, false};
inline constexpr GrowingPlantSpec kTwistingVinesSpec{
    &Blocks::TWISTING_VINES, &Blocks::TWISTING_VINES_PLANT, Direction::Up,
    false, false, false, false};

template <class W, const GrowingPlantSpec *Spec>
inline bool growingPlantCanSurviveT(W &world, Pos pos,
                                    const BlockState &state) {
  if constexpr (Spec == &kKelpSpec) {
    return aquatic_sim::kelpCanSurviveT(world, pos, state);
  }
  const Pos attachedToPos = pos.relative(tuff::opposite(Spec->growthDir));
  const BlockState attachedToState = world.getBlock(attachedToPos);
  if constexpr (Spec->checkCannotSupportKelp) {
    if (PlantWorldTraits<W>::hasBlockTag(
            world, attachedToState, "minecraft:cannot_support_kelp")) {
      return false;
    }
  }
  return attachedToState.is(*Spec->head) || attachedToState.is(*Spec->body) ||
         PlantWorldTraits<W>::faceSturdy(world, attachedToPos, attachedToState,
                                         Spec->growthDir, SupportType::Full);
}

template <class W, const GrowingPlantSpec *Spec>
inline void growingPlantTickT(W &world, Pos pos, const BlockState &state) {
  if constexpr (Spec == &kKelpSpec) {
    aquatic_sim::kelpTickT(world, pos, state);
    return;
  }
  if (!growingPlantCanSurviveT<W, Spec>(world, pos, state))
    PlantWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, true);
}

template <const GrowingPlantSpec *Spec>
inline BlockState growingPlantCopyExtra(const BlockState &from, BlockState to) {
  if constexpr (Spec == &kCaveVinesSpec) {
    return to.with("berries", from.getView("berries", "false"));
  } else {
    (void)from;
    return to;
  }
}

template <class W, const GrowingPlantSpec *Spec>
inline BlockState growingPlantHeadUpdateShapeT(W &world, Pos pos,
                                               const BlockState &state,
                                               Direction direction,
                                               Pos neighborPos,
                                               const BlockState &neighbor) {
  if constexpr (Spec == &kKelpSpec) {
    return aquatic_sim::kelpHeadUpdateShapeT(world, pos, state, direction,
                                             neighborPos, neighbor);
  }
  (void)neighborPos;
  if (direction == tuff::opposite(Spec->growthDir)) {
    if (!growingPlantCanSurviveT<W, Spec>(world, pos, state)) {
      world.scheduleTick(pos, state.block(), 1);
    } else {
      const BlockState fwd = world.getBlock(pos.relative(Spec->growthDir));
      if (fwd.is(*Spec->head) || fwd.is(*Spec->body))
        return growingPlantCopyExtra<Spec>(state, Spec->body->defaultState());
    }
  }
  if (direction != Spec->growthDir ||
      (!neighbor.is(*Spec->head) && !neighbor.is(*Spec->body))) {
    if (Spec->scheduleFluidTicks) {
      PlantWorldTraits<W>::scheduleWaterTick(world, pos);
    }
    return state;
  }
  return growingPlantCopyExtra<Spec>(state, Spec->body->defaultState());
}

template <class W, const GrowingPlantSpec *Spec>
inline BlockState growingPlantBodyUpdateShapeT(W &world, Pos pos,
                                               const BlockState &state,
                                               Direction direction,
                                               Pos neighborPos,
                                               const BlockState &neighbor) {
  if constexpr (Spec == &kKelpSpec) {
    return aquatic_sim::kelpBodyUpdateShapeT(world, pos, state, direction,
                                             neighborPos, neighbor);
  }
  (void)neighborPos;
  if (direction == tuff::opposite(Spec->growthDir) &&
      !growingPlantCanSurviveT<W, Spec>(world, pos, state)) {
    world.scheduleTick(pos, state.block(), 1);
  }
  if (direction == Spec->growthDir && !neighbor.is(*Spec->body) &&
      !neighbor.is(*Spec->head)) {
    const BlockState headState = Spec->head->defaultState().with(
        "age", std::to_string(world.random.nextInt(25)));
    return growingPlantCopyExtra<Spec>(state, headState);
  }
  if (Spec->scheduleFluidTicks) {
    PlantWorldTraits<W>::scheduleWaterTick(world, pos);
  }
  return state;
}

// ---- VineBlock ----
template <class W>
inline bool vineIsAcceptableNeighbourT(W &world, Pos neighbourPos,
                                       Direction dirToNeighbour) {
  const BlockState neighbourState = world.getBlock(neighbourPos);
  return PlantWorldTraits<W>::isFaceFullBlockSupportOrCollision(
      world, neighbourPos, neighbourState, dirToNeighbour);
}

template <class W>
inline bool vineCanSupportAtFaceT(W &world, Pos pos, Direction dir) {
  if (dir == Direction::Down)
    return false;
  if (vineIsAcceptableNeighbourT(world, pos.relative(dir), dir))
    return true;
  if (dir == Direction::Up)
    return false;
  const BlockState above = world.getBlock(pos.relative(Direction::Up));
  return above.is(Blocks::VINE) &&
         above.getView(facePropertyName(dir), "false") == "true";
}

template <class W>
inline BlockState vineGetUpdatedStateT(W &world, Pos pos, BlockState state) {
  const Pos abovePos = pos.relative(Direction::Up);
  if (state.getView("up", "false") == "true") {
    state = state.with(
        "up", vineIsAcceptableNeighbourT(world, abovePos, Direction::Up)
                  ? "true"
                  : "false");
  }
  for (Direction d : kHorizontalDirections) {
    const std::string_view prop = facePropertyName(d);
    if (state.getView(prop, "false") == "true") {
      state = state.with(prop,
                         vineCanSupportAtFaceT(world, pos, d) ? "true" : "false");
    }
  }
  return state;
}

inline int vineCountFaces(const BlockState &state) noexcept {
  int count = 0;
  for (Direction d : {Direction::Up, Direction::North, Direction::East,
                      Direction::South, Direction::West}) {
    if (state.getView(facePropertyName(d), "false") == "true")
      ++count;
  }
  return count;
}

template <class W>
inline bool vineCanSurviveT(W &world, Pos pos, const BlockState &state) {
  return vineCountFaces(vineGetUpdatedStateT(world, pos, state)) > 0;
}

template <class W>
inline BlockState vineUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                   Direction direction, Pos,
                                   const BlockState &) {
  if (direction == Direction::Down)
    return state;
  const BlockState updated = vineGetUpdatedStateT(world, pos, state);
  return vineCountFaces(updated) > 0 ? updated : tuff::airState();
}

// ---- BambooStalkBlock & BambooSaplingBlock ----
template <class W>
inline bool bambooCanSurviveT(W &world, Pos pos, const BlockState &) {
  return PlantWorldTraits<W>::hasBlockTag(
      world, world.getBlock(pos.relative(Direction::Down)),
      "minecraft:supports_bamboo");
}

template <class W>
inline void bambooTickT(W &world, Pos pos, const BlockState &state) {
  if (!bambooCanSurviveT(world, pos, state))
    PlantWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, true);
}

template <class W>
inline BlockState bambooUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                     Direction direction, Pos,
                                     const BlockState &neighbor) {
  if (!bambooCanSurviveT(world, pos, state))
    world.scheduleTick(pos, state.block(), 1);
  if (direction == Direction::Up && neighbor.is(Blocks::BAMBOO) &&
      parseIntView(neighbor.getView("age"), 0) >
          parseIntView(state.getView("age"), 0)) {
    return state.with("age", state.getView("age") == "1" ? "0" : "1");
  }
  return state;
}

template <class W>
inline BlockState bambooSaplingUpdateShapeT(W &world, Pos pos,
                                            const BlockState &state,
                                            Direction direction, Pos,
                                            const BlockState &neighbor) {
  if (!bambooCanSurviveT(world, pos, state))
    return tuff::airState();
  if (direction == Direction::Up && neighbor.is(Blocks::BAMBOO))
    return Blocks::BAMBOO.defaultState();
  return state;
}

// ---- CactusBlock ----
template <class W>
inline bool cactusCanSurviveT(W &world, Pos pos) {
  for (Direction d : kHorizontalDirections) {
    const BlockState neighbor = world.getBlock(pos.relative(d));
    if (tuff::blocksMotion(neighbor) ||
        tuff::fluidHasTag(tuff::fluidStateOf(neighbor).getType(),
                          FluidTag::Lava))
      return false;
  }
  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  const bool belowOk =
      belowState.is(Blocks::CACTUS) ||
      PlantWorldTraits<W>::hasBlockTag(world, belowState,
                                       "minecraft:supports_cactus");
  return belowOk &&
         !tuff::isLiquidBlock(world.getBlock(pos.relative(Direction::Up)));
}

template <class W>
inline bool cactusCanSurviveFnT(W &world, Pos pos, const BlockState &) {
  return cactusCanSurviveT(world, pos);
}

template <class W>
inline BlockState cactusUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                     Direction, Pos, const BlockState &) {
  if (!cactusCanSurviveT(world, pos))
    world.scheduleTick(pos, state.block(), 1);
  return state;
}

template <class W>
inline void cactusTickT(W &world, Pos pos, const BlockState &) {
  if (!cactusCanSurviveT(world, pos))
    PlantWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, true);
}

// ---- SugarCaneBlock ----
template <class W>
inline bool sugarCaneCanSurviveT(W &world, Pos pos) {
  const Pos below = pos.relative(Direction::Down);
  const BlockState stateBelow = world.getBlock(below);
  if (stateBelow.is(Blocks::SUGAR_CANE))
    return true;
  if (!PlantWorldTraits<W>::hasBlockTag(world, stateBelow,
                                        "minecraft:supports_sugar_cane"))
    return false;
  for (Direction d : kHorizontalDirections) {
    const BlockState blockState = world.getBlock(below.relative(d));
    const FluidState fluidState = tuff::fluidStateOf(blockState);
    if (tuff::fluidHasTag(fluidState.getType(), FluidTag::Water) ||
        PlantWorldTraits<W>::hasBlockTag(
            world, blockState, "minecraft:supports_sugar_cane_adjacently"))
      return true;
  }
  return false;
}

template <class W>
inline bool sugarCaneCanSurviveFnT(W &world, Pos pos, const BlockState &) {
  return sugarCaneCanSurviveT(world, pos);
}

template <class W>
inline BlockState sugarCaneUpdateShapeT(W &world, Pos pos,
                                        const BlockState &state, Direction, Pos,
                                        const BlockState &) {
  if (!sugarCaneCanSurviveT(world, pos))
    world.scheduleTick(pos, state.block(), 1);
  return state;
}

template <class W>
inline void sugarCaneTickT(W &world, Pos pos, const BlockState &) {
  if (!sugarCaneCanSurviveT(world, pos))
    PlantWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, true);
}

// ---- SeaPickleBlock (consistent with B3 aquatic_core.hpp) ----
template <class W>
inline bool seaPickleCanSurviveT(W &world, Pos pos, const BlockState &state) {
  return aquatic_sim::seaPickleCanSurviveT(world, pos, state);
}

template <class W>
inline BlockState seaPickleUpdateShapeT(W &world, Pos pos,
                                        const BlockState &state,
                                        Direction dir, Pos neighborPos,
                                        const BlockState &neighbor) {
  return aquatic_sim::seaPickleUpdateShapeT(world, pos, state, dir, neighborPos,
                                            neighbor);
}

} // namespace tuff::plant_sim
