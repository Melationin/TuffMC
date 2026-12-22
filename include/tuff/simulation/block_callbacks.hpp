#pragma once

namespace tuff {
class BlockRef;
class BlockState;
enum class Direction;
struct Pos;

// Shared by the embedded block registry and host-owned tables. The native
// scheduled tick carries Random&, while smaller hosts may own their RNG.
template <class W, class... TickArgs> struct BlockUpdateCallbacks {
  using OnPlaceFn = void (*)(W &world, Pos pos, const BlockState &state,
                             const BlockState &oldState, bool movedByPiston);
  using AffectRemovalFn = void (*)(W &world, Pos pos, const BlockState &state,
                                   bool movedByPiston);
  using NeighborChangedFn = void (*)(W &world, Pos pos, const BlockState &state,
                                     const BlockRef &source,
                                     bool movedByPiston);
  using UpdateShapeFn = BlockState (*)(W &world, Pos pos,
                                       const BlockState &state,
                                       Direction direction, Pos neighborPos,
                                       const BlockState &neighbor);
  using UpdateIndirectNeighbourShapesFn = void (*)(W &world, Pos pos,
                                                   const BlockState &state,
                                                   int flags, int limit);
  using ScheduledTickFn = void (*)(W &, Pos, const BlockState &, TickArgs...);
  using BlockEventFn = bool (*)(W &world, Pos pos, const BlockState &state,
                                int type, int data);

  OnPlaceFn onPlace = nullptr;
  AffectRemovalFn affectNeighborsAfterRemoval = nullptr;
  NeighborChangedFn neighborChanged = nullptr;
  UpdateShapeFn updateShape = nullptr;
  UpdateIndirectNeighbourShapesFn updateIndirectNeighbourShapes = nullptr;
  ScheduledTickFn tick = nullptr;
  BlockEventFn triggerEvent = nullptr;
};

template <class W> struct BlockSignalCallbacks {
  using IsSignalSourceFn = bool (*)(const W &world, const BlockState &state);
  using GetSignalFn = int (*)(const W &world, Pos pos, const BlockState &state,
                              Direction direction);
  using GetDirectSignalFn = int (*)(const W &world, Pos pos,
                                    const BlockState &state,
                                    Direction direction);
  using GetAnalogOutputSignalFn = int (*)(W &world, Pos pos,
                                          const BlockState &state,
                                          Direction direction);

  IsSignalSourceFn isSignalSource = nullptr;
  GetSignalFn getSignal = nullptr;
  GetDirectSignalFn getDirectSignal = nullptr;
  GetAnalogOutputSignalFn getAnalogOutputSignal = nullptr;
};

} // namespace tuff
