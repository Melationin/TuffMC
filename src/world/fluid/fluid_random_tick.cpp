#include "tuff/world/fluid/fluid.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/random_tick.hpp"

namespace tuff {
namespace {

bool isLavaFlammable(const RandomTickAccess &level, Pos pos) {
  if (level.isInsideBuildHeight(pos.y) && !level.hasChunkAt(pos))
    return false;
  return level.getBlock(pos).block().metadata().ignitedByLava;
}

bool hasLavaFlammableNeighbours(const RandomTickAccess &level, Pos pos) {
  constexpr Direction kDirs[] = {Direction::Down, Direction::Up,
                                 Direction::North, Direction::South,
                                 Direction::West, Direction::East};
  for (Direction dir : kDirs) {
    if (isLavaFlammable(level, pos.relative(dir)))
      return true;
  }
  return false;
}

RandomTickResult lavaFluidRandomTickImpl(RandomTickAccess &level,
                                         const Pos &pos, Random &random) {
  if (!level.canSpreadFireAround(pos))
    return RandomTickResult::Applied;
  const int passes = random.nextInt(3);
  if (passes > 0) {
    Pos testPos = pos;
    for (int pass = 0; pass < passes; ++pass) {
      testPos = Pos{testPos.x + random.nextInt(3) - 1, testPos.y + 1,
                    testPos.z + random.nextInt(3) - 1};
      if (!level.isLoaded(testPos))
        return RandomTickResult::Applied;
      const BlockState state = level.getBlock(testPos);
      if (state.isAir()) {
        if (hasLavaFlammableNeighbours(level, testPos)) {
          level.setBlockAndUpdate(testPos,
                                  baseFireStateForPlacement(level, testPos));
          return RandomTickResult::Applied;
        }
      } else if (stateBlocksMotion(state)) {
        return RandomTickResult::Applied;
      }
    }
  } else {
    for (int i = 0; i < 3; ++i) {
      const Pos testPos{pos.x + random.nextInt(3) - 1, pos.y,
                        pos.z + random.nextInt(3) - 1};
      if (!level.isLoaded(testPos))
        return RandomTickResult::Applied;
      const Pos above = testPos.relative(Direction::Up);
      if (level.getBlock(above).isAir() && isLavaFlammable(level, testPos)) {
        // LavaFluid.randomTick passes testPos (not above) to BaseFireBlock.getState.
        level.setBlockAndUpdate(above,
                                baseFireStateForPlacement(level, testPos));
      }
    }
  }
  return RandomTickResult::Applied;
}

} // namespace

namespace detail {

void registerLavaRandomTickHandler() noexcept {
  setLavaRandomTickHandler(&lavaFluidRandomTickImpl);
}

namespace {
struct LavaRandomTickAutoRegister {
  LavaRandomTickAutoRegister() noexcept { registerLavaRandomTickHandler(); }
};
const LavaRandomTickAutoRegister kLavaRandomTickAutoRegister;
} // namespace

} // namespace detail
} // namespace tuff
