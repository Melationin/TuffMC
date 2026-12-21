#pragma once

#include "tuff/core/pos.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include <string>

namespace tuff::falling {

inline bool isWater(const FluidState &fs) {
  return !fs.isEmpty() && fs.getType().isSame(Fluids::water());
}

template <class W, class Clip>
bool waterContact(W &world, Pos &pos, bool concrete, double speedSquared,
                  Clip firstHit) {
  if (!concrete)
    return false;
  const bool wet = isWater(fluidStateOf(world.getBlock(pos)));
  if (speedSquared > 1.0) {
    if (auto hit = firstHit(); hit && isWater(fluidStateOf(world.getBlock(*hit)))) {
      pos = *hit;
      return true;
    }
  }
  return wet;
}

template <class W, class Replaceable, class IsFire, class Survives>
bool canPlace(W &world, Pos pos, const BlockState &current, bool wet,
              Replaceable replaceable, IsFire isFire, Survives survives) {
  const bool mayReplace = replaceable(current);
  const auto below = world.getBlock(pos.relative(Direction::Down));
  const bool free = below.isAir() || isFire(below) ||
      isLiquidBlock(below) || below.block().metadata().replaceable ||
      replaceable(below);
  const bool supported = survives() && (!free || wet);
  return mayReplace && supported;
}

inline BlockState landedState(BlockState state, const BlockState &current) {
  if (state.getView("waterlogged", "") == "false" &&
      fluidStateOf(current).is(Fluids::water()))
    return state.with("waterlogged", "true");
  return state;
}

inline BlockState solidifiedConcreteState(const BlockState &powder) {
  std::string name = powder.name();
  const auto suffix = name.rfind("_powder");
  if (suffix != std::string::npos)
    name.resize(suffix);
  return BlockState(name);
}

template <class W, class Sturdy>
bool touchesWaterForConcrete(W &world, Pos pos,
                             const BlockState &replaced, Sturdy faceSturdy) {
  // Matches ConcretePowderBlock.shouldSolidify / touchesLiquid
  // (ConcretePowderBlock.java:50-75).
  if (isWater(fluidStateOf(replaced)))
    return true;
  Pos testPos = pos;
  for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                      Direction::South, Direction::West, Direction::East}) {
    BlockState state = world.getBlock(testPos);
    if (d != Direction::Down ||
        isWater(fluidStateOf(state))) {
      testPos = pos.relative(d);
      state = world.getBlock(testPos);
      if (isWater(fluidStateOf(state)) &&
          !faceSturdy(world, testPos, state, opposite(d))) {
        return true;
      }
    }
  }
  return false;
}

} // namespace tuff::falling
