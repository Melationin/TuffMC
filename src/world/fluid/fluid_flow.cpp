#include "tuff/world/fluid/fluid_flow.hpp"
#include "world/fluid/fluid_world_traits.hpp"

// `World` 侧流体流动转发层：直接转发至 `tuff::fluid_sim` 模板核心，
// 确保 `World` 与 `FixedGridWorld` 共享同一份 26.1 流体流动模拟实现。
namespace tuff {

bool fluidCanPassThroughWall(World &world, Direction direction, Pos sourcePos,
                             const BlockState &sourceState, Pos targetPos,
                             const BlockState &targetState) {
  return fluid_sim::fluidCanPassThroughWallT(world, direction, sourcePos,
                                             sourceState, targetPos,
                                             targetState);
}

bool fluidShapesSealSharedFace(const VoxelShape &source,
                               const VoxelShape &target, Direction direction) {
  return fluid_sim::fluidShapesSealSharedFace(source, target, direction);
}

float fluidHeight(World &world, Pos pos, const FluidState &state) {
  return fluid_sim::fluidHeightT(world, pos, state);
}

FluidState fluidNewLiquid(World &world, Pos pos, const BlockState &blockState,
                          const Fluid &self) {
  return fluid_sim::fluidNewLiquidT(world, pos, blockState, self);
}

void fluidSpread(World &world, Pos pos, const BlockState &blockState,
                 const FluidState &state) {
  fluid_sim::fluidSpreadT(world, pos, blockState, state);
}

bool liquidShouldSpreadLiquid(World &world, Pos pos, const BlockState &state) {
  return fluid_sim::liquidShouldSpreadLiquidT(world, pos, state);
}

void fluidTick(World &world, Pos pos, const BlockState &blockState,
               const FluidState &state) {
  fluid_sim::fluidTickT(world, pos, blockState, state);
}

Vec3 fluidFlow(World &world, Pos pos, const FluidState &state) {
  return fluid_sim::fluidFlowT(world, pos, state);
}

int fluidSpreadDelay(World &world, Pos pos, const Fluid &self,
                     const FluidState &oldState, const FluidState &newState) {
  return fluid_sim::fluidSpreadDelayT(world, pos, self, oldState, newState);
}

bool isWaterloggedHost(const BlockState &state) {
  return fluid_sim::isWaterloggedHost(state);
}

bool canPlaceLiquid(const BlockState &state, const Fluid &type) {
  return fluid_sim::canPlaceLiquid(state, type);
}

bool placeLiquid(World &world, Pos pos, const BlockState &state,
                 const FluidState &fluidState) {
  return fluid_sim::placeLiquidT(world, pos, state, fluidState);
}

void liquidOnPlace(World &world, Pos pos, const BlockState &state) {
  fluid_sim::liquidOnPlaceT(world, pos, state);
}

void liquidNeighborChanged(World &world, Pos pos, const BlockState &state) {
  fluid_sim::liquidNeighborChangedT(world, pos, state);
}

void liquidUpdateShape(World &world, Pos pos, const BlockState &state,
                       const BlockState &neighbor) {
  fluid_sim::liquidUpdateShapeT(world, pos, state, neighbor);
}

} // namespace tuff
