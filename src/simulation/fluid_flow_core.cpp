#ifdef TUFF_CARPET
#include "../../mods/carpet/extra_rules.hpp"
#endif
#include "tuff/simulation/fluid/fluid_flow_core.hpp"

#include <cmath>

namespace tuff::fluid_sim {

bool isWaterloggedHost(const BlockState &state) {
  return state.block().isWaterloggedHost();
}

bool canPlaceLiquid(const BlockState &state, const Fluid &type) {
  if (detail::isNonFillableLiquidContainer(state))
    return false;
  return type.is(Fluids::water());
}

bool fluidShapesSealSharedFace(const VoxelShape &source,
                               const VoxelShape &target, Direction direction) {
  return detail::mergedFaceOccludes(source, target, direction);
}

namespace detail {

bool canHoldAnyFluid(const BlockState &state) {
  if (state.block().isLiquidContainer())
    return true;
#ifdef TUFF_CARPET
  if (carpet::liquidDamageDisabled)
    return state.isAir() || state.is(Blocks::WATER) || state.is(Blocks::LAVA);
#endif
  if (blocksMotion(state))
    return false;
  return !state.block().hasClassFlag(BlockClassFlag::Door) &&
         !state.block().hasClassFlag(BlockClassFlag::Sign) &&
         !state.is(Blocks::LADDER) && !state.is(Blocks::SUGAR_CANE) &&
         !state.is(Blocks::BUBBLE_COLUMN) && !state.is(Blocks::NETHER_PORTAL) &&
         !state.is(Blocks::END_PORTAL) && !state.is(Blocks::END_GATEWAY) &&
         !state.is(Blocks::STRUCTURE_VOID);
}

bool isNonFillableLiquidContainer(const BlockState &state) {
  if (state.block().isSlab() && state.getView("type") == "double")
    return true;
  return state.is(Blocks::SEAGRASS) || state.is(Blocks::TALL_SEAGRASS) ||
         state.is(Blocks::KELP) || state.is(Blocks::KELP_PLANT);
}

bool mergedFaceOccludes(const VoxelShape &source, const VoxelShape &target,
                        Direction direction) {
  bool covered[16][16] = {};

  const auto mark = [&](const VoxelShape &shape, Direction faceDir) {
    for (const ShapeBox &box : shape) {
      double face = 0.0, u0 = 0.0, u1 = 0.0, v0 = 0.0, v1 = 0.0;
      switch (faceDir) {
      case Direction::Up:
        face = box.y1;
        u0 = box.x0;
        u1 = box.x1;
        v0 = box.z0;
        v1 = box.z1;
        break;
      case Direction::Down:
        face = box.y0;
        u0 = box.x0;
        u1 = box.x1;
        v0 = box.z0;
        v1 = box.z1;
        break;
      case Direction::North:
        face = box.z0;
        u0 = box.x0;
        u1 = box.x1;
        v0 = box.y0;
        v1 = box.y1;
        break;
      case Direction::South:
        face = box.z1;
        u0 = box.x0;
        u1 = box.x1;
        v0 = box.y0;
        v1 = box.y1;
        break;
      case Direction::West:
        face = box.x0;
        u0 = box.z0;
        u1 = box.z1;
        v0 = box.y0;
        v1 = box.y1;
        break;
      case Direction::East:
        face = box.x1;
        u0 = box.z0;
        u1 = box.z1;
        v0 = box.y0;
        v1 = box.y1;
        break;
      }
      const double limit =
          (faceDir == Direction::Up || faceDir == Direction::South ||
           faceDir == Direction::East)
              ? 16.0
              : 0.0;
      if (std::abs(face - limit) > 1e-6)
        continue;
      for (int i = 0; i < 16; ++i) {
        const double cu = i + 0.5;
        if (cu < u0 || cu > u1)
          continue;
        for (int j = 0; j < 16; ++j) {
          const double cv = j + 0.5;
          if (cv >= v0 && cv <= v1)
            covered[i][j] = true;
        }
      }
    }
  };
  mark(source, direction);
  mark(target, opposite(direction));
  for (int i = 0; i < 16; ++i)
    for (int j = 0; j < 16; ++j)
      if (!covered[i][j])
        return false;
  return true;
}

bool isFullCube(const VoxelShape &shape) {
  return shape.size() == 1 && shape[0].x0 == 0 && shape[0].y0 == 0 &&
         shape[0].z0 == 0 && shape[0].x1 == 16 && shape[0].y1 == 16 &&
         shape[0].z1 == 16;
}

std::array<SharedFaceCacheEntry, kSharedFaceCacheSize> &sharedFaceCache() {
  static thread_local std::array<SharedFaceCacheEntry, kSharedFaceCacheSize>
      cache{};
  return cache;
}

std::size_t sharedFaceSlot(BlockState::Id source, BlockState::Id target,
                           Direction direction) {
  std::uint64_t key =
      static_cast<std::uint64_t>(source) * 0x9E3779B185EBCA87ULL;
  key ^= static_cast<std::uint64_t>(target) + 0x517CC1B727220A95ULL +
         (key << 6) + (key >> 2);
  key ^= static_cast<std::uint64_t>(direction) * 0x94D049BB133111EBULL;
  key ^= key >> 30;
  key *= 0xBF58476D1CE4E5B9ULL;
  key ^= key >> 27;
  return static_cast<std::size_t>(key) & (kSharedFaceCacheSize - 1);
}

} // namespace detail
} // namespace tuff::fluid_sim
