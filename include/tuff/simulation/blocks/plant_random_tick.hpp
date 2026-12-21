#pragma once

#include "tuff/simulation/blocks/crop_random_tick.hpp"
#include "tuff/simulation/blocks/growing_plant_core.hpp"

namespace tuff::plant_sim {

template <const GrowingPlantSpec *Spec, class Level, class Rng>
RandomTickResult growingPlantHeadRandomTick(Level &level, Pos pos,
                                             const BlockState &state,
                                             Rng &random) {
  constexpr double probability = Spec == &kKelpSpec ? 0.14 : 0.1;
  const int age = parseIntView(state.getView("age"), 25);
  if (age >= 25 || random.nextDouble() >= probability)
    return RandomTickResult::Applied;
  const Pos growthPos = pos.relative(Spec->growthDir);
  const BlockState target = level.getBlock(growthPos);
  const bool canGrow =
      Spec == &kKelpSpec ? target.is(Blocks::WATER) : target.isAir();
  if (!canGrow)
    return RandomTickResult::Applied;
  BlockState next = state.with("age", intDigitView(age + 1));
  if constexpr (Spec->hasBerries)
    next = next.with("berries", random.nextFloat() < 0.11f ? "true" : "false");
  level.setBlockAndUpdate(growthPos, next);
  return RandomTickResult::Applied;
}

template <class Level, class Rng>
void growBambooStalk(Level &level, Pos pos, const BlockState &state,
                     Rng &random, int height) {
  const BlockState below = level.getBlock(pos.relative(Direction::Down));
  const Pos twoBelowPos{pos.x, pos.y - 2, pos.z};
  const BlockState twoBelow = level.getBlock(twoBelowPos);
  std::string_view leaves = "none";
  if (height >= 1) {
    if (!below.is(Blocks::BAMBOO) || below.getView("leaves") == "none") {
      leaves = "small";
    } else if (below.is(Blocks::BAMBOO) && below.getView("leaves") != "none") {
      leaves = "large";
      if (twoBelow.is(Blocks::BAMBOO)) {
        level.setBlock(pos.relative(Direction::Down),
                       below.with("leaves", "small"), 3);
        level.setBlock(twoBelowPos, twoBelow.with("leaves", "none"), 3);
      }
    }
  }
  const std::string_view age =
      (state.getView("age") != "1" && !twoBelow.is(Blocks::BAMBOO)) ? "0" : "1";
  const std::string_view stage =
      ((height < 11 || random.nextFloat() >= 0.25f) && height != 15) ? "0"
                                                                     : "1";
  level.setBlock(pos.relative(Direction::Up),
                 Blocks::BAMBOO.defaultState()
                     .with("age", age)
                     .with("leaves", leaves)
                     .with("stage", stage),
                 3);
}

template <class Level, class Rng>
RandomTickResult bambooStalkRandomTick(Level &level, Pos pos,
                                       const BlockState &state,
                                       Rng &random) {
  if (state.getView("stage") != "0")
    return RandomTickResult::Applied;
  if (random.nextInt(3) != 0)
    return RandomTickResult::Applied;
  const Pos above = pos.relative(Direction::Up);
  if (!level.getBlock(above).isAir())
    return RandomTickResult::Applied;
  const auto brightness = level.maxLocalRawBrightness(above);
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness < 9)
    return RandomTickResult::Applied;
  int heightBelow = 0;
  while (heightBelow < 16 &&
         level.getBlock({pos.x, pos.y - (heightBelow + 1), pos.z})
             .is(Blocks::BAMBOO)) {
    ++heightBelow;
  }
  const int height = heightBelow + 1;
  if (height >= 16)
    return RandomTickResult::Applied;
  growBambooStalk(level, pos, state, random, height);
  return RandomTickResult::Applied;
}

template <class Level, class Rng>
RandomTickResult bambooSaplingRandomTick(Level &level, Pos pos,
                                         const BlockState &, Rng &random) {
  if (random.nextInt(3) != 0)
    return RandomTickResult::Applied;
  const Pos above = pos.relative(Direction::Up);
  if (!level.getBlock(above).isAir())
    return RandomTickResult::Applied;
  const auto brightness = level.maxLocalRawBrightness(above);
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness >= 9) {
    level.setBlock(above, Blocks::BAMBOO.defaultState().with("leaves", "small"),
                   3);
  }
  return RandomTickResult::Applied;
}

template <class Level, class Rng>
RandomTickResult sugarCaneRandomTick(Level &level, Pos pos,
                                     const BlockState &state, Rng &) {
  const Pos above = pos.relative(Direction::Up);
  if (!level.getBlock(above).isAir())
    return RandomTickResult::Applied;
  int height = 1;
  while (level.getBlock({pos.x, pos.y - height, pos.z}).is(Blocks::SUGAR_CANE))
    ++height;
  if (height >= 3)
    return RandomTickResult::Applied;
  const int age = parseIntView(state.getView("age"), 0);
  if (age == 15) {
    level.setBlockAndUpdate(above, Blocks::SUGAR_CANE.defaultState());
    level.setBlock(pos, state.with("age", "0"), 260);
  } else {
    level.setBlock(pos, state.with("age", intDigitView(age + 1)), 260);
  }
  return RandomTickResult::Applied;
}

template <class Level, class Rng>
RandomTickResult cactusRandomTick(Level &level, Pos pos,
                                  const BlockState &state, Rng &random) {
  const Pos above = pos.relative(Direction::Up);
  if (!level.getBlock(above).isAir())
    return RandomTickResult::Applied;
  int height = 1;
  const int age = parseIntView(state.getView("age"), 0);
  while (level.getBlock({pos.x, pos.y - height, pos.z}).is(Blocks::CACTUS)) {
    if (++height == 3 && age == 15)
      return RandomTickResult::Applied;
  }
  if (age == 8 && cactusCanSurviveT(level, above)) {
    const double flowerChance = height >= 3 ? 0.25 : 0.1;
    if (random.nextDouble() <= flowerChance)
      level.setBlockAndUpdate(above, Blocks::CACTUS_FLOWER.defaultState());
  } else if (age == 15 && height < 3) {
    level.setBlockAndUpdate(above, Blocks::CACTUS.defaultState());
    const BlockState zeroed = state.with("age", "0");
    level.setBlock(pos, zeroed, 260);
    level.neighborChanged(above, Blocks::CACTUS);
  }
  if (age < 15)
    level.setBlock(pos, state.with("age", intDigitView(age + 1)), 260);
  return RandomTickResult::Applied;
}

template <class Level, class Rng>
using PlantTickFn = RandomTickResult (*)(Level &, Pos, const BlockState &, Rng &);

// Both hosts select the same rules for the eight growing plant blocks.
template <class Level, class Rng>
PlantTickFn<Level, Rng> growingPlantTicker(const Block &block) {
  if (&block == &Blocks::KELP)
    return &growingPlantHeadRandomTick<&kKelpSpec>;
  if (&block == &Blocks::CAVE_VINES)
    return &growingPlantHeadRandomTick<&kCaveVinesSpec>;
  if (&block == &Blocks::WEEPING_VINES)
    return &growingPlantHeadRandomTick<&kWeepingVinesSpec>;
  if (&block == &Blocks::TWISTING_VINES)
    return &growingPlantHeadRandomTick<&kTwistingVinesSpec>;
  if (&block == &Blocks::BAMBOO)
    return &bambooStalkRandomTick;
  if (&block == &Blocks::BAMBOO_SAPLING)
    return &bambooSaplingRandomTick;
  if (&block == &Blocks::SUGAR_CANE)
    return &sugarCaneRandomTick;
  if (&block == &Blocks::CACTUS)
    return &cactusRandomTick;
  return nullptr;
}

// Opt in to growing plants as well as crops. Other random ticks are outside
// this handler's scope (notably tree generation and chorus branching).
struct PlantRandomTicks {
  template <class Grid>
  void operator()(Grid &grid, Pos pos, const BlockState &state) const {
    if (!stateIsRandomlyTickingId(state.id()))
      return;
    const auto tick = growingPlantTicker<Grid, decltype(grid.random)>(state.block());
    if (!tick) {
      CropRandomTicks{}(grid, pos, state);
      return;
    }
    if (tick(grid, pos, state, grid.random) == RandomTickResult::Unsupported)
      throw std::logic_error("plant random tick requires local brightness");
  }
};

} // namespace tuff::plant_sim
