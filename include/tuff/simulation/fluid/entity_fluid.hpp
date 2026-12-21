#pragma once

#include "tuff/simulation/entity_motion.hpp"
#include "tuff/simulation/fluid/fluid_flow_core.hpp"

namespace tuff::sim {

// Section-backed hosts can feed just the occupied cells from their own index.
template <class Tracker, class Flow>
void sampleFluidCell(Tracker &tracker, double surface, double feet,
                     bool ignoreCurrent, Flow flowAt) {
  tracker.height = std::max(surface - feet, tracker.height);
  if (!ignoreCurrent) {
    Vec3 flow = flowAt();
    if (tracker.height < 0.4)
      flow = flow * tracker.height;
    tracker.accumulateCurrent(flow);
  }
}

struct FluidSample {
  double height = 0;
  Vec3 current{};
  int count = 0;

  void accumulateCurrent(Vec3 flow) {
    current += flow;
    ++count;
  }
  void push(Vec3 &motion, double scale) const {
    applyFluidCurrent(motion, current, count, scale, false);
  }
};

// Water first, then lava. Query the shrunken bounds, but measure depth from
// the original feet. Readers only need getBlock for this traversal.
template <bool WithFlow, class Reader>
std::array<FluidSample, 2> sampleFluids(Reader &reader, Aabb bounds) {
  std::array<FluidSample, 2> out{};
  const auto box = bounds.deflate(0.001);
  const int ex = static_cast<int>(std::ceil(box.maxX));
  const int ey = static_cast<int>(std::ceil(box.maxY));
  const int ez = static_cast<int>(std::ceil(box.maxZ));
  for (int x = collisionFloorToInt(box.minX); x < ex; ++x)
    for (int y = collisionFloorToInt(box.minY); y < ey; ++y)
      for (int z = collisionFloorToInt(box.minZ); z < ez; ++z) {
        const Pos pos{x, y, z};
        const auto state = reader.getBlock(pos);
        if (!blockStateHasFluid(state.id()))
          continue;
        const auto fs = fluidStateOf(state);
        const bool lava = fs.getType().isSame(Fluids::lava());
        if (!lava && !fs.getType().isSame(Fluids::water()))
          continue;
        const double top = double(y) + fluid_sim::fluidHeightT(reader, pos, fs);
        if (top >= box.minY)
          sampleFluidCell(out[lava], top, bounds.minY, !WithFlow, [&] {
            if constexpr (WithFlow)
              return fluid_sim::fluidFlowT(reader, pos, fs);
            else
              return Vec3{};
          });
      }
  return out;
}

} // namespace tuff::sim
