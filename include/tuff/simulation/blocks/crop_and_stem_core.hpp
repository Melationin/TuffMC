#pragma once
// 独立农作物、茎杆、可可豆、耕地与土径模拟模板核心（零 World / Entity /
// Fluid / GameEvent / Loot / RandomTickAccess / tuff_core 依赖）。
#include "tuff/simulation/blocks/plant_common.hpp"

#include <string_view>

namespace tuff::plant_sim {

inline constexpr char kTagSupportsVegetation[] =
    "minecraft:supports_vegetation";
inline constexpr char kTagSupportsCrops[] = "minecraft:supports_crops";
inline constexpr char kTagSupportsNetherWart[] =
    "minecraft:supports_nether_wart";
inline constexpr char kTagSupportsPumpkinStem[] =
    "minecraft:supports_pumpkin_stem";
inline constexpr char kTagSupportsMelonStem[] = "minecraft:supports_melon_stem";

template <class W>
inline bool cropHasSupportTagT(W &world, Pos pos, std::string_view tag) {
  return PlantWorldTraits<W>::hasBlockTag(
      world, world.getBlock(pos.relative(Direction::Down)), tag);
}

template <class W, const char *Tag>
inline bool cropTaggedCanSurviveT(W &world, Pos pos, const BlockState &) {
  return cropHasSupportTagT(world, pos, Tag);
}

template <class W, const char *Tag>
inline BlockState cropTaggedUpdateShapeT(W &world, Pos pos,
                                         const BlockState &state, Direction,
                                         Pos, const BlockState &) {
  return cropHasSupportTagT(world, pos, Tag) ? state : tuff::airState();
}

template <class W>
inline bool cropSufficientLightT(const W &world, Pos pos) {
  const auto b = PlantWorldTraits<W>::rawBrightness(world, pos);
  return !b || *b >= 8;
}

template <class W>
inline bool cropCanSurviveT(W &world, Pos pos, const BlockState &) {
  return cropSufficientLightT(world, pos) &&
         cropHasSupportTagT(world, pos, kTagSupportsCrops);
}

template <class W>
inline BlockState cropUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                   Direction, Pos, const BlockState &) {
  return cropCanSurviveT(world, pos, state) ? state : tuff::airState();
}

// ---- PitcherCropBlock ----
template <class W>
inline bool pitcherCropCanSurviveT(W &world, Pos pos, const BlockState &state) {
  if (state.getView("half", "lower") == "upper") {
    const BlockState below = world.getBlock(pos.relative(Direction::Down));
    return below.is(Blocks::PITCHER_CROP) &&
           below.getView("half", "lower") == "lower";
  }
  return cropSufficientLightT(world, pos) &&
         cropHasSupportTagT(world, pos, kTagSupportsCrops);
}

template <class W>
inline BlockState pitcherCropUpdateShapeT(W &world, Pos pos,
                                          const BlockState &state,
                                          Direction direction, Pos,
                                          const BlockState &neighbor) {
  const int age = parseIntView(state.getView("age"), 0);
  if (age >= 3) {
    const std::string_view half = state.getView("half", "lower");
    const bool isLower = (half == "lower");
    if ((direction != Direction::Up && direction != Direction::Down) ||
        isLower != (direction == Direction::Up) ||
        (neighbor.is(Blocks::PITCHER_CROP) &&
         neighbor.getView("half", "lower") != half)) {
      return (isLower && direction == Direction::Down &&
              !pitcherCropCanSurviveT(world, pos, state))
                 ? tuff::airState()
                 : state;
    }
    return tuff::airState();
  }
  return pitcherCropCanSurviveT(world, pos, state) ? state : tuff::airState();
}

// ---- CocoaBlock ----
template <class W>
inline bool cocoaCanSurviveT(W &world, Pos pos, const BlockState &state) {
  const Direction dir =
      tuff::directionFromString(state.getView("facing", "north"));
  const BlockState support = world.getBlock(pos.relative(dir));
  return PlantWorldTraits<W>::hasBlockTag(world, support,
                                          "minecraft:supports_cocoa");
}

template <class W>
inline BlockState cocoaUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                    Direction direction, Pos,
                                    const BlockState &) {
  const Direction facing =
      tuff::directionFromString(state.getView("facing", "north"));
  if (direction == facing && !cocoaCanSurviveT(world, pos, state))
    return tuff::airState();
  return state;
}

// ---- AttachedStemBlock ----
template <class W, const Block *FruitBlock, const Block *StemBlockPtr,
          const char *Tag>
inline BlockState attachedStemUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state,
                                           Direction direction, Pos,
                                           const BlockState &neighbor) {
  const Direction facing =
      tuff::directionFromString(state.getView("facing", "north"));
  if (!neighbor.is(*FruitBlock) && direction == facing) {
    return StemBlockPtr->defaultState().with("age", "7");
  }
  return cropHasSupportTagT(world, pos, Tag) ? state : tuff::airState();
}

// ---- FarmlandBlock / DirtPathBlock ----
template <class W>
inline bool farmlandCanSurviveT(W &world, Pos pos, const BlockState &) {
  const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
  return !tuff::blocksMotion(aboveState) ||
         PlantWorldTraits<W>::hasBlockTag(world, aboveState,
                                          "minecraft:maintains_farmland");
}

template <class W>
inline BlockState farmlandUpdateShapeT(W &world, Pos pos,
                                       const BlockState &state,
                                       Direction direction, Pos,
                                       const BlockState &) {
  if (direction == Direction::Up && !farmlandCanSurviveT(world, pos, state))
    world.scheduleTick(pos, Blocks::FARMLAND, 1);
  return state;
}

template <class W>
inline void farmlandTickT(W &world, Pos pos, const BlockState &state) {
  if (!farmlandCanSurviveT(world, pos, state))
    PlantWorldTraits<W>::turnToDirt(world, pos);
}

template <class W>
inline bool dirtPathCanSurviveT(W &world, Pos pos, const BlockState &) {
  const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
  return !tuff::blocksMotion(aboveState) || aboveState.block().isFenceGate();
}

template <class W>
inline BlockState dirtPathUpdateShapeT(W &world, Pos pos,
                                       const BlockState &state,
                                       Direction direction, Pos,
                                       const BlockState &) {
  if (direction == Direction::Up && !dirtPathCanSurviveT(world, pos, state))
    world.scheduleTick(pos, Blocks::DIRT_PATH, 1);
  return state;
}

template <class W>
inline void dirtPathTickT(W &world, Pos pos, const BlockState &) {
  PlantWorldTraits<W>::turnToDirt(world, pos);
}

} // namespace tuff::plant_sim
