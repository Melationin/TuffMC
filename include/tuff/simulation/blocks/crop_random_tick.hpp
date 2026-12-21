#pragma once

#include "tuff/simulation/blocks/plant_common.hpp"

#include <stdexcept>

namespace tuff::plant_sim {

template <class Level, class Rng>
RandomTickResult cocoaRandomTick(Level &level, Pos pos,
                                 const BlockState &state, Rng &random) {
  if (random.nextInt(5) != 0)
    return RandomTickResult::Applied;
  const int age = parseIntView(state.getView("age"), 2);
  if (age < 2)
    level.setBlock(pos, state.with("age", intDigitView(age + 1)), 2);
  return RandomTickResult::Applied;
}

template <class Level, class Rng>
RandomTickResult netherWartRandomTick(Level &level, Pos pos,
                                      const BlockState &state, Rng &random) {
  const int age = parseIntView(state.getView("age"), 3);
  if (age < 3 && random.nextInt(10) == 0)
    level.setBlock(pos, state.with("age", intDigitView(age + 1)), 2);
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
        if (parseIntView(s.getView("moisture"), 0) > 0)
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

template <int maxAge, bool threeTickMod = false,
          const Block *torchflowerDone = nullptr, class Level, class Rng>
RandomTickResult cropRandomTick(Level &level, Pos pos, const BlockState &state,
                                Rng &random) {
  if (threeTickMod && random.nextInt(3) == 0)
    return RandomTickResult::Applied;
  const auto brightness = level.maxLocalRawBrightness(pos);
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness < 9)
    return RandomTickResult::Applied;
  const int age = parseIntView(state.getView("age"), maxAge);
  if (age >= maxAge)
    return RandomTickResult::Applied;
  const float speed = cropGrowthSpeed(level, pos, state.block());
  if (random.nextInt(static_cast<int>(25.0f / speed) + 1) == 0) {
    const int nextAge = age + 1;
    if constexpr (torchflowerDone != nullptr) {
      if (nextAge == maxAge) {
        level.setBlock(pos, torchflowerDone->defaultState(), 2);
        return RandomTickResult::Applied;
      }
    }
    level.setBlock(pos, state.with("age", intDigitView(nextAge)), 2);
  }
  return RandomTickResult::Applied;
}

// Opt-in subset for bounded worlds. Leave unrelated blocks alone, including
// farmland, whose moisture changes require weather and fluid queries.
struct CropRandomTicks {
  template <class Grid>
  void operator()(Grid &grid, Pos pos, const BlockState &state) const {
    if (!stateIsRandomlyTickingId(state.id()))
      return;
    RandomTickResult result;
    if (state.is(Blocks::COCOA))
      result = cocoaRandomTick(grid, pos, state, grid.random);
    else if (state.is(Blocks::NETHER_WART))
      result = netherWartRandomTick(grid, pos, state, grid.random);
    else if (state.is(Blocks::WHEAT) || state.is(Blocks::POTATOES) ||
             state.is(Blocks::CARROTS))
      result = cropRandomTick<7>(grid, pos, state, grid.random);
    else if (state.is(Blocks::BEETROOTS))
      result = cropRandomTick<3, true>(grid, pos, state, grid.random);
    else if (state.is(Blocks::TORCHFLOWER_CROP))
      result = cropRandomTick<2, true, &Blocks::TORCHFLOWER>(
          grid, pos, state, grid.random);
    else
      return;
    if (result == RandomTickResult::Unsupported)
      throw std::logic_error("crop random tick requires local brightness");
  }
};

} // namespace tuff::plant_sim
