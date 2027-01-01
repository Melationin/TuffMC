#pragma once
// 独立红石火把与墙上红石火把（RedstoneTorchBlock / RedstoneWallTorchBlock）模板核心。
#include "tuff/simulation/redstone/common.hpp"

namespace tuff::redstone_sim {

namespace torch_detail {

template <class W>
inline void torchNotifyNeighbors(W &world, Pos pos, const BlockState &state) {
  const auto &source = state.block();
  for (Direction d : kAllDirections)
    world.updateNeighborsAt(pos.relative(d), source);
}

template <class W>
inline bool torchHasNeighborSignal(const W &world, Pos pos,
                                   const BlockState &state) {
  if (state.is(Blocks::REDSTONE_WALL_TORCH)) {
    const Direction opp = opposite(redstone_sim::directionOf(state));
    return world.hasSignal(pos.relative(opp), opp);
  }
  return world.hasSignal(pos.relative(Direction::Down), Direction::Down);
}

template <class W>
inline bool torchIsToggledTooFrequently(W &world, Pos pos, bool add) {
  auto &toggles = world.recentTorchToggles();
  if (add)
    toggles.push_back({pos, world.gameTime()});
  int count = 0;
  for (const auto &t : toggles) {
    if (t.pos == pos) {
      if (++count >= 8)
        return true;
    }
  }
  return false;
}

} // namespace torch_detail

template <class W> inline bool redstoneTorchCanSurviveT(W &world, Pos pos) {
  const Pos below = pos.relative(Direction::Down);
  return RedstoneWorldTraits<W>::faceSturdy(
      world, below, world.getBlock(below), Direction::Up, SupportType::Center);
}

template <class W>
inline bool redstoneWallTorchCanSurviveT(W &world, Pos pos, Direction facing) {
  if (!isHorizontal(facing))
    return false;
  const Pos support = pos.relative(opposite(facing));
  return RedstoneWorldTraits<W>::faceSturdy(
      world, support, world.getBlock(support), facing, SupportType::Full);
}

template <class W>
inline void redstoneTorchOnPlaceT(W &world, Pos pos, const BlockState &state,
                                  const BlockState &, bool) {
  torch_detail::torchNotifyNeighbors(world, pos, state);
}

template <class W>
inline void redstoneTorchAffectRemovalT(W &world, Pos pos,
                                        const BlockState &state,
                                        bool movedByPiston) {
  if (!movedByPiston)
    torch_detail::torchNotifyNeighbors(world, pos, state);
}

template <class W>
inline void redstoneTorchNeighborChangedT(W &world, Pos pos,
                                          const BlockState &state,
                                          const BlockRef &, bool) {
  if (litOf(state) == torch_detail::torchHasNeighborSignal(world, pos, state) &&
      !world.willTickThisTick(pos, state.block()))
    world.scheduleTick(pos, state.block(), 2);
}

template <class W>
inline BlockState redstoneTorchUpdateShapeT(W &world, Pos pos,
                                            const BlockState &state,
                                            Direction direction, Pos,
                                            const BlockState &) {
  if (direction == Direction::Down && !redstoneTorchCanSurviveT(world, pos))
    return airState();
  return state;
}

template <class W>
inline BlockState redstoneWallTorchUpdateShapeT(W &world, Pos pos,
                                                const BlockState &state,
                                                Direction direction, Pos,
                                                const BlockState &) {
  if (opposite(direction) == redstone_sim::directionOf(state) &&
      !redstoneWallTorchCanSurviveT(world, pos,
                                    redstone_sim::directionOf(state)))
    return airState();
  return state;
}

template <class W>
inline void redstoneTorchTickT(W &world, Pos pos, const BlockState &state) {
  const bool neighborSignal =
      torch_detail::torchHasNeighborSignal(world, pos, state);
  auto &toggles = world.recentTorchToggles();
  while (!toggles.empty() && world.gameTime() - toggles.front().when > 60)
    toggles.pop_front();

  if (litOf(state)) {
    if (neighborSignal) {
      if (!writeSignal(world, pos, state.with(PropertyKind::Lit, std::uint8_t{0}), 3))
        return;
      if (torch_detail::torchIsToggledTooFrequently(world, pos, true)) {
        RedstoneWorldTraits<W>::levelEventTorchBurnout(world, pos);
        world.scheduleTick(pos, world.getBlock(pos).block(), 160);
      }
    }
  } else if (!neighborSignal &&
             !torch_detail::torchIsToggledTooFrequently(world, pos, false)) {
    world.setBlock(pos, state.with(PropertyKind::Lit, std::uint8_t{1}), 3);
  }
}

template <class W>
inline bool redstoneTorchIsSignalSourceT(const W &, const BlockState &) {
  return true;
}

template <class W>
inline int redstoneTorchGetSignalT(const W &, Pos, const BlockState &st,
                                   Direction d) {
  return (litOf(st) && d != Direction::Up) ? 15 : 0;
}

template <class W>
inline int redstoneTorchGetDirectSignalT(const W &, Pos, const BlockState &st,
                                         Direction d) {
  return (d == Direction::Down && litOf(st)) ? 15 : 0;
}

template <class W>
inline int redstoneWallTorchGetSignalT(const W &, Pos, const BlockState &state,
                                       Direction direction) {
  return (litOf(state) && redstone_sim::directionOf(state) != direction) ? 15
                                                                         : 0;
}

template <class W>
inline int redstoneWallTorchGetDirectSignalT(const W &w, Pos p,
                                             const BlockState &st,
                                             Direction d) {
  return d == Direction::Down ? redstoneWallTorchGetSignalT(w, p, st, d) : 0;
}

} // namespace tuff::redstone_sim
