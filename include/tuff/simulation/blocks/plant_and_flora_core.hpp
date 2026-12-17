#pragma once
// 独立陆生植物、花盆、树苗、菌类、覆雪地表、垂悬苍白苔藓与多面地衣模拟模板核心
// （零 World / Entity / GameEvent / Loot / RandomTickAccess / tuff_core 依赖）。
#include "tuff/simulation/blocks/plant_common.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace tuff::plant_sim {

inline constexpr char kTagFloraVegetation[] = "minecraft:supports_vegetation";
inline constexpr char kTagFloraDryVegetation[] =
    "minecraft:supports_dry_vegetation";
inline constexpr char kTagFloraWitherRose[] = "minecraft:supports_wither_rose";
inline constexpr char kTagFloraAzalea[] = "minecraft:supports_azalea";
inline constexpr char kTagFloraCrimsonRoots[] =
    "minecraft:supports_crimson_roots";
inline constexpr char kTagFloraWarpedRoots[] = "minecraft:supports_warped_roots";
inline constexpr char kTagFloraNetherSprouts[] =
    "minecraft:supports_nether_sprouts";
inline constexpr char kTagFloraCrimsonFungus[] =
    "minecraft:supports_crimson_fungus";
inline constexpr char kTagFloraWarpedFungus[] =
    "minecraft:supports_warped_fungus";

// ---- FlowerPotBlock ----
template <class W>
inline BlockState flowerPotUpdateShapeT(W &world, Pos pos,
                                        const BlockState &state,
                                        Direction direction, Pos,
                                        const BlockState &) {
  if (direction == Direction::Down &&
      !PlantWorldTraits<W>::canSurvive(world, pos, state))
    return tuff::airState();
  return state;
}

// ---- Tagged support vegetation / flowers / saplings / roots / fungi ----
template <class W>
inline bool belowHasSupportTagT(W &world, Pos pos, std::string_view tag) {
  const BlockState support = world.getBlock(pos.relative(Direction::Down));
  return PlantWorldTraits<W>::hasBlockTag(world, support, tag);
}

template <class W, const char *Tag>
inline bool taggedSupportCanSurviveT(W &world, Pos pos, const BlockState &) {
  return belowHasSupportTagT(world, pos, Tag);
}

template <class W, const char *Tag>
inline BlockState taggedSupportUpdateShapeT(W &world, Pos pos,
                                            const BlockState &state, Direction,
                                            Pos, const BlockState &) {
  return belowHasSupportTagT(world, pos, Tag) ? state : tuff::airState();
}

// ---- CactusFlowerBlock ----
template <class W>
inline bool cactusFlowerCanSurviveT(W &world, Pos pos, const BlockState &) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  return PlantWorldTraits<W>::hasBlockTag(
             world, belowState, "minecraft:support_override_cactus_flower") ||
         PlantWorldTraits<W>::faceSturdy(world, belowPos, belowState,
                                         Direction::Up, SupportType::Center);
}

template <class W>
inline BlockState cactusFlowerUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state, Direction,
                                           Pos, const BlockState &) {
  return cactusFlowerCanSurviveT(world, pos, state) ? state : tuff::airState();
}

// ---- LilyPadBlock ----
template <class W>
inline bool lilyPadCanSurviveT(W &world, Pos pos, const BlockState &) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  const FluidState belowFluid = tuff::fluidStateOf(belowState);
  const FluidState aboveFluid = tuff::fluidStateOf(world.getBlock(pos));
  return (belowFluid.isSourceOfType(Fluids::water()) ||
          PlantWorldTraits<W>::hasBlockTag(world, belowState,
                                           "minecraft:supports_lily_pad")) &&
         aboveFluid.isEmpty();
}

template <class W>
inline BlockState lilyPadUpdateShapeT(W &world, Pos pos,
                                      const BlockState &state, Direction, Pos,
                                      const BlockState &) {
  return lilyPadCanSurviveT(world, pos, state) ? state : tuff::airState();
}

// ---- LeafLitterBlock ----
template <class W>
inline bool leafLitterCanSurviveT(W &world, Pos pos, const BlockState &) {
  const Pos belowPos = pos.relative(Direction::Down);
  return PlantWorldTraits<W>::faceSturdy(world, belowPos,
                                         world.getBlock(belowPos),
                                         Direction::Up, SupportType::Full);
}

template <class W>
inline BlockState leafLitterUpdateShapeT(W &world, Pos pos,
                                         const BlockState &state, Direction,
                                         Pos, const BlockState &) {
  return leafLitterCanSurviveT(world, pos, state) ? state : tuff::airState();
}

// ---- DoublePlantBlock / TallFlowerBlock ----
template <class W>
inline bool doublePlantCanSurviveT(W &world, Pos pos, const BlockState &state) {
  if (state.getView("half", "lower") == "upper") {
    const BlockState below = world.getBlock(pos.relative(Direction::Down));
    return below.is(state.block()) && below.getView("half", "lower") == "lower";
  }
  return belowHasSupportTagT(world, pos, kTagFloraVegetation);
}

template <class W>
inline BlockState doublePlantUpdateShapeT(W &world, Pos pos,
                                          const BlockState &state,
                                          Direction direction, Pos,
                                          const BlockState &neighbor) {
  const std::string_view half = state.getView("half", "lower");
  const bool isLower = (half == "lower");
  if ((direction != Direction::Up && direction != Direction::Down) ||
      isLower != (direction == Direction::Up) ||
      (neighbor.is(state.block()) &&
       neighbor.getView("half", "lower") != half)) {
    return (isLower && direction == Direction::Down &&
            !doublePlantCanSurviveT(world, pos, state))
               ? tuff::airState()
               : state;
  }
  return tuff::airState();
}

// ---- MangrovePropaguleBlock ----
template <class W>
inline bool mangrovePropaguleCanSurviveT(W &world, Pos pos,
                                         const BlockState &state) {
  if (state.getView("hanging", "false") == "true") {
    const BlockState above = world.getBlock(pos.relative(Direction::Up));
    return PlantWorldTraits<W>::hasBlockTag(
        world, above, "minecraft:supports_hanging_mangrove_propagule");
  }
  return belowHasSupportTagT(world, pos, "minecraft:supports_mangrove_propagule");
}

template <class W>
inline BlockState mangrovePropaguleUpdateShapeT(W &world, Pos pos,
                                                const BlockState &state,
                                                Direction, Pos,
                                                const BlockState &) {
  if (state.getView("waterlogged", "false") == "true") {
    PlantWorldTraits<W>::scheduleWaterTick(world, pos);
  }
  return mangrovePropaguleCanSurviveT(world, pos, state) ? state
                                                         : tuff::airState();
}

// ---- MushroomBlock / HugeMushroomBlock ----
template <class W>
inline bool mushroomCanSurviveT(W &world, Pos pos, const BlockState &) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState below = world.getBlock(belowPos);
  if (PlantWorldTraits<W>::hasBlockTag(
          world, below, "minecraft:overrides_mushroom_light_requirement")) {
    return true;
  }
  return PlantWorldTraits<W>::rawBrightness(world, pos).value_or(0) < 13 &&
         PlantWorldTraits<W>::isSolidRender(world, belowPos, below);
}

template <class W>
inline BlockState mushroomUpdateShapeT(W &world, Pos pos,
                                       const BlockState &state, Direction, Pos,
                                       const BlockState &) {
  return mushroomCanSurviveT(world, pos, state) ? state : tuff::airState();
}

template <class W>
inline BlockState hugeMushroomUpdateShapeT(W &, Pos, const BlockState &state,
                                           Direction direction, Pos,
                                           const BlockState &neighbor) {
  if (neighbor.is(state.block()))
    return state.with(tuff::directionNameView(direction), "false");
  return state;
}

// ---- HangingRoots / SporeBlossom / Snowy ----
template <class W>
inline bool hangingRootsCanSurviveT(W &world, Pos pos, const BlockState &) {
  const Pos abovePos = pos.relative(Direction::Up);
  return PlantWorldTraits<W>::faceSturdy(world, abovePos,
                                         world.getBlock(abovePos),
                                         Direction::Down, SupportType::Full);
}

template <class W>
inline BlockState hangingRootsUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state,
                                           Direction direction, Pos,
                                           const BlockState &) {
  if (direction == Direction::Up &&
      !hangingRootsCanSurviveT(world, pos, state))
    return tuff::airState();
  if (state.getView("waterlogged", "false") == "true") {
    PlantWorldTraits<W>::scheduleWaterTick(world, pos);
  }
  return state;
}

template <class W>
inline bool sporeBlossomCanSurviveT(W &world, Pos pos, const BlockState &) {
  const Pos abovePos = pos.relative(Direction::Up);
  return PlantWorldTraits<W>::faceSturdy(world, abovePos,
                                         world.getBlock(abovePos),
                                         Direction::Down, SupportType::Center) &&
         !tuff::fluidHasTag(tuff::fluidStateOf(world.getBlock(pos)).getType(),
                            FluidTag::Water);
}

template <class W>
inline BlockState sporeBlossomUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state,
                                           Direction direction, Pos,
                                           const BlockState &) {
  if (direction == Direction::Up &&
      !sporeBlossomCanSurviveT(world, pos, state))
    return tuff::airState();
  return state;
}

template <class W>
inline BlockState snowyUpdateShapeT(W &world, Pos, const BlockState &state,
                                    Direction direction, Pos,
                                    const BlockState &neighbor) {
  if (direction == Direction::Up) {
    const bool snowy =
        PlantWorldTraits<W>::hasBlockTag(world, neighbor, "minecraft:snow");
    return state.with(PropertyKind::Snowy,
                      snowy ? std::uint8_t{1} : std::uint8_t{0});
  }
  return state;
}

// ---- HangingMossBlock (minecraft:pale_hanging_moss) ----
template <class W>
inline bool hangingMossCanStayAtPositionT(W &world, Pos pos) {
  const Pos neighbourPos = pos.relative(Direction::Up);
  const BlockState blockState = world.getBlock(neighbourPos);
  return PlantWorldTraits<W>::faceSturdy(world, neighbourPos, blockState,
                                         Direction::Down) ||
         blockState.is(Blocks::PALE_HANGING_MOSS);
}

template <class W>
inline bool hangingMossCanSurviveT(W &world, Pos pos, const BlockState &) {
  return hangingMossCanStayAtPositionT(world, pos);
}

template <class W>
inline BlockState hangingMossUpdateShapeT(W &world, Pos pos,
                                          const BlockState &state, Direction,
                                          Pos, const BlockState &) {
  if (!hangingMossCanStayAtPositionT(world, pos))
    world.scheduleTick(pos, state.block(), 1);
  const bool hasMossBelow = world.getBlock(pos.relative(Direction::Down))
                                .is(Blocks::PALE_HANGING_MOSS);
  return state.with("tip", hasMossBelow ? "false" : "true");
}

template <class W>
inline void hangingMossTickT(W &world, Pos pos, const BlockState &) {
  if (!hangingMossCanStayAtPositionT(world, pos))
    PlantWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, true);
}

// ---- MultifaceBlock (GlowLichen / ResinClump) ----
template <class W>
inline bool multifaceCanAttachToT(W &world, Direction dirToNeighbour,
                                  Pos neighbourPos,
                                  const BlockState &neighbourState) {
  return PlantWorldTraits<W>::isFaceFullBlockSupportOrCollision(
      world, neighbourPos, neighbourState, dirToNeighbour);
}

template <class W>
inline bool multifaceCanAttachToT(W &world, Pos pos, Direction dirToNeighbour) {
  const Pos neighbourPos = pos.relative(dirToNeighbour);
  return multifaceCanAttachToT(world, dirToNeighbour, neighbourPos,
                               world.getBlock(neighbourPos));
}

inline bool multifaceHasFace(const BlockState &state, Direction dir) noexcept {
  const std::string_view prop = multifaceFacePropertyName(dir);
  return !prop.empty() && state.getView(prop, "false") == "true";
}

inline bool multifaceHasAnyFace(const BlockState &state) noexcept {
  for (Direction d : kAllDirections) {
    if (multifaceHasFace(state, d))
      return true;
  }
  return false;
}

inline bool multifaceHasAnyVacantFace(const BlockState &state) noexcept {
  for (Direction d : kAllDirections) {
    if (!multifaceHasFace(state, d))
      return true;
  }
  return false;
}

template <class W>
inline bool multifaceCanSurviveT(W &world, Pos pos, const BlockState &state) {
  bool hasAtLeastOneFace = false;
  for (Direction dir : kAllDirections) {
    if (multifaceHasFace(state, dir)) {
      if (!multifaceCanAttachToT(world, pos, dir))
        return false;
      hasAtLeastOneFace = true;
    }
  }
  return hasAtLeastOneFace;
}

template <class W>
inline BlockState multifaceUpdateShapeT(W &world, Pos, const BlockState &state,
                                        Direction dirToNeighbour,
                                        Pos neighbourPos,
                                        const BlockState &neighbourState) {
  if (!multifaceHasAnyFace(state))
    return tuff::airState();
  if (multifaceHasFace(state, dirToNeighbour) &&
      !multifaceCanAttachToT(world, dirToNeighbour, neighbourPos,
                             neighbourState)) {
    const BlockState removed =
        state.with(multifaceFacePropertyName(dirToNeighbour), "false");
    return multifaceHasAnyFace(removed) ? removed : tuff::airState();
  }
  return state;
}

// ---- MossyCarpetBlock (minecraft:pale_moss_carpet) ----
template <class W>
inline bool mossyCarpetCanSurviveT(W &world, Pos pos, const BlockState &state) {
  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  return state.getView("bottom", "true") == "true"
             ? !belowState.isAir()
             : (belowState.is(Blocks::PALE_MOSS_CARPET) &&
                belowState.getView("bottom", "true") == "true");
}

inline bool mossyCarpetHasFaces(const BlockState &state) noexcept {
  if (state.getView("bottom", "true") == "true")
    return true;
  for (Direction dir : kHorizontalDirections) {
    if (state.getView(tuff::directionNameView(dir), "none") != "none")
      return true;
  }
  return false;
}

template <class W>
inline bool mossyCarpetCanSupportAtFaceT(W &world, Pos pos, Direction dir) {
  return dir == Direction::Up ? false : multifaceCanAttachToT(world, pos, dir);
}

template <class W>
inline BlockState mossyCarpetGetUpdatedStateT(BlockState state, W &world, Pos pos,
                                            bool createSides) {
  const bool isBase = state.getView("bottom", "true") == "true";
  createSides = createSides || isBase;
  std::optional<BlockState> aboveState;
  std::optional<BlockState> belowState;
  for (Direction dir : kHorizontalDirections) {
    const std::string_view prop = tuff::directionNameView(dir);
    std::string_view side = "none";
    if (mossyCarpetCanSupportAtFaceT(world, pos, dir)) {
      side = createSides ? "low" : state.getView(prop, "none");
      if (side == "low") {
        if (!aboveState)
          aboveState = world.getBlock(pos.relative(Direction::Up));
        if (aboveState->is(Blocks::PALE_MOSS_CARPET) &&
            aboveState->getView(prop, "none") != "none" &&
            aboveState->getView("bottom", "true") != "true") {
          side = "tall";
        }
        if (!isBase) {
          if (!belowState)
            belowState = world.getBlock(pos.relative(Direction::Down));
          if (belowState->is(Blocks::PALE_MOSS_CARPET) &&
              belowState->getView(prop, "none") == "none") {
            side = "none";
          }
        }
      }
    }
    state = state.with(prop, side);
  }
  return state;
}

template <class W>
inline BlockState mossyCarpetUpdateShapeT(W &world, Pos pos,
                                          const BlockState &state, Direction,
                                          Pos, const BlockState &) {
  if (!mossyCarpetCanSurviveT(world, pos, state))
    return tuff::airState();
  const BlockState next = mossyCarpetGetUpdatedStateT(state, world, pos, false);
  return mossyCarpetHasFaces(next) ? next : tuff::airState();
}

} // namespace tuff::plant_sim
