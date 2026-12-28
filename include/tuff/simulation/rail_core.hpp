#pragma once
// 独立铁轨方块核心（零 World / Entity 继承树 / tuff_core 依赖）：
// 提供 `RailShape` 纯数据查询，以及模板化 `RailStateT<W>` 与普通/动力/探测/激活铁轨的
// 完整 26.1 放置、邻居更新、移除与计划刻逻辑，供 `World` 与 `FixedGridWorld` 共用。
#ifdef TUFF_CARPET
#include "mods/carpet/redstone.hpp"
#endif
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff {

RailShape railShapeFromName(std::string_view name);
std::string railShapeName(RailShape shape);
bool railShapeIsSlope(RailShape shape);
RailShape railShapeOf(const BlockState &state);
bool railIsStraight(const BlockState &state);
int railSignal(const BlockState &state);
std::pair<Pos, Pos> railExits(RailShape shape);

namespace rail_core {

template <class W> struct RailWorldTraits {
  static bool isSignalSource(const W &w, const BlockState &state) {
    return w.isSignalSource(state);
  }
  static bool faceSturdyRigidUp(W &w, Pos pos, const BlockState &state) {
    return faceSturdyT(w, pos, state, Direction::Up, SupportType::Rigid);
  }
  static void dropBlockLoot(W &, Pos, const BlockState &) noexcept {}
  static void updateNeighbourForOutputSignal(W &, Pos, const Block &) noexcept {
  }
  template <class E> static bool isMinecart(const E *entity) noexcept {
    return entity != nullptr && entity->isMinecart();
  }
};

namespace detail {

inline bool straightRail(const BlockState &s) noexcept {
  return !s.is(Blocks::RAIL);
}

inline bool sameRailType(const BlockState &a, const BlockState &b) noexcept {
  return a.sameBlock(b);
}

template <class W>
inline bool isRailInWorld(const W &world, const BlockState &state) {
  return isRailBlock(state) && world.hasTag(state, BlockTag::Rails);
}

template <class W> inline bool fullSupport(W &world, Pos pos) {
  if (!world.isLoaded(pos))
    return false;
  const BlockState state = world.getBlock(pos);
  if (state.isAir() || isLiquidBlock(state) || isRailBlock(state))
    return false;
  return RailWorldTraits<W>::faceSturdyRigidUp(world, pos, state);
}

template <class W> class RailStateT {
public:
  RailStateT(W &world, Pos pos, BlockState state)
      : world_(world), pos_(pos), state_(std::move(state)),
        straight_(straightRail(state_)) {
    updateConnections(railShapeOf(state_));
  }

  const std::vector<Pos> &connections() const noexcept { return connections_; }

  int countPotentialConnections() const {
    int count = 0;
    for (auto d : {Direction::North, Direction::South, Direction::West,
                   Direction::East})
      if (hasRail(pos_.relative(d)))
        ++count;
    return count;
  }

  BlockState place(bool hasSignal, bool first, RailShape defaultShape) {
    Pos north = pos_.relative(Direction::North);
    Pos south = pos_.relative(Direction::South);
    Pos west = pos_.relative(Direction::West);
    Pos east = pos_.relative(Direction::East);
    bool n = hasNeighborRail(north), s = hasNeighborRail(south),
         w = hasNeighborRail(west), e = hasNeighborRail(east);
    std::optional<RailShape> shape;
    bool northOrSouth = n || s, westOrEast = w || e;
    if (northOrSouth && !westOrEast)
      shape = RailShape::NorthSouth;
    if (westOrEast && !northOrSouth)
      shape = RailShape::EastWest;
    bool southAndEast = s && e, southAndWest = s && w,
         northAndEast = n && e, northAndWest = n && w;
    if (!straight_) {
      if (southAndEast && !n && !w)
        shape = RailShape::SouthEast;
      else if (southAndWest && !n && !e)
        shape = RailShape::SouthWest;
      else if (northAndWest && !s && !e)
        shape = RailShape::NorthWest;
      else if (northAndEast && !s && !w)
        shape = RailShape::NorthEast;
    }
    if (!shape) {
      if (northOrSouth && westOrEast)
        shape = defaultShape;
      else if (northOrSouth)
        shape = RailShape::NorthSouth;
      else if (westOrEast)
        shape = RailShape::EastWest;
      if (!straight_) {
        if (hasSignal) {
          if (southAndEast)
            shape = RailShape::SouthEast;
          if (southAndWest)
            shape = RailShape::SouthWest;
          if (northAndEast)
            shape = RailShape::NorthEast;
          if (northAndWest)
            shape = RailShape::NorthWest;
        } else {
          if (northAndWest)
            shape = RailShape::NorthWest;
          if (northAndEast)
            shape = RailShape::NorthEast;
          if (southAndWest)
            shape = RailShape::SouthWest;
          if (southAndEast)
            shape = RailShape::SouthEast;
        }
      }
    }
    // RailState.place checks slopes only for a direction selected by
    // connections. A rejected high rail cannot turn the fallback into a ramp.
    if (shape == RailShape::NorthSouth) {
      if (isRailInWorld(world_, world_.getBlock(north.relative(Direction::Up))))
        shape = RailShape::AscendingNorth;
      if (isRailInWorld(world_, world_.getBlock(south.relative(Direction::Up))))
        shape = RailShape::AscendingSouth;
    }
    if (shape == RailShape::EastWest) {
      if (isRailInWorld(world_, world_.getBlock(east.relative(Direction::Up))))
        shape = RailShape::AscendingEast;
      if (isRailInWorld(world_, world_.getBlock(west.relative(Direction::Up))))
        shape = RailShape::AscendingWest;
    }
    if (!shape)
      shape = defaultShape;
    updateConnections(*shape);
    state_ = state_.with(PropertyKind::Shape, static_cast<std::uint8_t>(*shape));
    if (first || world_.getBlock(pos_) != state_) {
      world_.setBlock(pos_, state_, 3);
      for (auto connection : connections_) {
        auto neighbor = getRail(connection);
        if (!neighbor)
          continue;
        neighbor->removeSoftConnections();
        if (neighbor->canConnectTo(*this))
          neighbor->connectTo(*this);
      }
    }
    return state_;
  }

private:
  bool hasRail(Pos pos) const {
    return isRailInWorld(world_, world_.getBlock(pos)) ||
           isRailInWorld(world_, world_.getBlock(pos.relative(Direction::Up))) ||
           isRailInWorld(world_, world_.getBlock(pos.relative(Direction::Down)));
  }

  std::optional<RailStateT> getRail(Pos pos) const {
    auto state = world_.getBlock(pos);
    if (isRailInWorld(world_, state))
      return RailStateT(world_, pos, state);
    auto above = pos.relative(Direction::Up);
    state = world_.getBlock(above);
    if (isRailInWorld(world_, state))
      return RailStateT(world_, above, state);
    auto below = pos.relative(Direction::Down);
    state = world_.getBlock(below);
    if (isRailInWorld(world_, state))
      return RailStateT(world_, below, state);
    return std::nullopt;
  }

  bool hasConnection(Pos pos) const {
    for (auto connection : connections_)
      if (connection.x == pos.x && connection.z == pos.z)
        return true;
    return false;
  }

  bool connectsTo(const RailStateT &rail) const {
    return hasConnection(rail.pos_);
  }

  bool canConnectTo(const RailStateT &rail) const {
    return connectsTo(rail) || connections_.size() != 2;
  }

  void connectTo(RailStateT &rail) {
    connections_.push_back(rail.pos_);
    Pos north = pos_.relative(Direction::North);
    Pos south = pos_.relative(Direction::South);
    Pos west = pos_.relative(Direction::West);
    Pos east = pos_.relative(Direction::East);
    bool n = hasConnection(north), s = hasConnection(south),
         w = hasConnection(west), e = hasConnection(east);
    RailShape shape = RailShape::NorthSouth;
    if (n || s)
      shape = RailShape::NorthSouth;
    if (w || e)
      shape = RailShape::EastWest;
    if (!straight_) {
      if (s && e && !n && !w)
        shape = RailShape::SouthEast;
      if (s && w && !n && !e)
        shape = RailShape::SouthWest;
      if (n && w && !s && !e)
        shape = RailShape::NorthWest;
      if (n && e && !s && !w)
        shape = RailShape::NorthEast;
    }
    if (shape == RailShape::NorthSouth) {
      if (isRailInWorld(world_, world_.getBlock(north.relative(Direction::Up))))
        shape = RailShape::AscendingNorth;
      if (isRailInWorld(world_, world_.getBlock(south.relative(Direction::Up))))
        shape = RailShape::AscendingSouth;
    }
    if (shape == RailShape::EastWest) {
      if (isRailInWorld(world_, world_.getBlock(east.relative(Direction::Up))))
        shape = RailShape::AscendingEast;
      if (isRailInWorld(world_, world_.getBlock(west.relative(Direction::Up))))
        shape = RailShape::AscendingWest;
    }
    state_ = state_.with(PropertyKind::Shape, static_cast<std::uint8_t>(shape));
    world_.setBlock(pos_, state_, 3);
  }

  bool hasNeighborRail(Pos pos) {
    auto rail = getRail(pos);
    if (!rail)
      return false;
    rail->removeSoftConnections();
    return rail->canConnectTo(*this);
  }

  void removeSoftConnections() {
    for (std::size_t i = 0; i < connections_.size();) {
      auto rail = getRail(connections_[i]);
      if (rail && rail->connectsTo(*this))
        connections_[i++] = rail->pos_;
      else
        connections_.erase(connections_.begin() +
                           static_cast<std::ptrdiff_t>(i));
    }
  }

  void updateConnections(RailShape shape) {
    connections_.clear();
    switch (shape) {
    case RailShape::NorthSouth:
      connections_.push_back(pos_.relative(Direction::North));
      connections_.push_back(pos_.relative(Direction::South));
      break;
    case RailShape::EastWest:
      connections_.push_back(pos_.relative(Direction::West));
      connections_.push_back(pos_.relative(Direction::East));
      break;
    case RailShape::AscendingEast:
      connections_.push_back(pos_.relative(Direction::West));
      connections_.push_back(
          pos_.relative(Direction::East).relative(Direction::Up));
      break;
    case RailShape::AscendingWest:
      connections_.push_back(
          pos_.relative(Direction::West).relative(Direction::Up));
      connections_.push_back(pos_.relative(Direction::East));
      break;
    case RailShape::AscendingNorth:
      connections_.push_back(
          pos_.relative(Direction::North).relative(Direction::Up));
      connections_.push_back(pos_.relative(Direction::South));
      break;
    case RailShape::AscendingSouth:
      connections_.push_back(pos_.relative(Direction::North));
      connections_.push_back(
          pos_.relative(Direction::South).relative(Direction::Up));
      break;
    case RailShape::SouthEast:
      connections_.push_back(pos_.relative(Direction::East));
      connections_.push_back(pos_.relative(Direction::South));
      break;
    case RailShape::SouthWest:
      connections_.push_back(pos_.relative(Direction::West));
      connections_.push_back(pos_.relative(Direction::South));
      break;
    case RailShape::NorthWest:
      connections_.push_back(pos_.relative(Direction::West));
      connections_.push_back(pos_.relative(Direction::North));
      break;
    case RailShape::NorthEast:
      connections_.push_back(pos_.relative(Direction::East));
      connections_.push_back(pos_.relative(Direction::North));
      break;
    }
  }

  W &world_;
  Pos pos_;
  BlockState state_;
  bool straight_;
  std::vector<Pos> connections_;
};

template <class W>
inline bool shouldBeRemoved(W &world, Pos pos, RailShape shape) {
  if (!fullSupport(world, pos.relative(Direction::Down)))
    return true;
  switch (shape) {
  case RailShape::AscendingEast:
    return !fullSupport(world, pos.relative(Direction::East));
  case RailShape::AscendingWest:
    return !fullSupport(world, pos.relative(Direction::West));
  case RailShape::AscendingNorth:
    return !fullSupport(world, pos.relative(Direction::North));
  case RailShape::AscendingSouth:
    return !fullSupport(world, pos.relative(Direction::South));
  default:
    return false;
  }
}

template <class W>
inline BlockState updateDir(W &world, Pos pos, const BlockState &state,
                            bool first) {
  RailShape current = railShapeOf(state);
  return RailStateT<W>(world, pos, state)
      .place(world.hasNeighborSignal(pos), first, current);
}

template <class W>
inline bool findPoweredRailSignal(W &world, Pos pos, const BlockState &state,
                                  bool forward, int searchDepth) {
#ifdef TUFF_CARPET
  if (searchDepth >= carpet::railPowerLimit - 1)
#else
  if (searchDepth >= 8)
#endif
    return false;
  int x = pos.x, y = pos.y, z = pos.z;
  bool checkBelow = true;
  RailShape shape = railShapeOf(state);
  switch (shape) {
  case RailShape::NorthSouth:
    z += forward ? 1 : -1;
    break;
  case RailShape::EastWest:
    x += forward ? -1 : 1;
    break;
  case RailShape::AscendingEast:
    if (forward)
      --x;
    else {
      ++x;
      ++y;
      checkBelow = false;
    }
    shape = RailShape::EastWest;
    break;
  case RailShape::AscendingWest:
    if (forward) {
      --x;
      ++y;
      checkBelow = false;
    } else
      ++x;
    shape = RailShape::EastWest;
    break;
  case RailShape::AscendingNorth:
    if (forward)
      ++z;
    else {
      --z;
      ++y;
      checkBelow = false;
    }
    shape = RailShape::NorthSouth;
    break;
  case RailShape::AscendingSouth:
    if (forward) {
      ++z;
      ++y;
      checkBelow = false;
    } else
      --z;
    shape = RailShape::NorthSouth;
    break;
  default:
    break;
  }
  auto sameRailWithPower = [&](Pos check) {
    auto checkState = world.getBlock(check);
    if (!sameRailType(checkState, state))
      return false;
    RailShape myShape = railShapeOf(checkState);
    if (shape == RailShape::EastWest &&
        (myShape == RailShape::NorthSouth ||
         myShape == RailShape::AscendingNorth ||
         myShape == RailShape::AscendingSouth))
      return false;
    if (shape == RailShape::NorthSouth &&
        (myShape == RailShape::EastWest ||
         myShape == RailShape::AscendingEast ||
         myShape == RailShape::AscendingWest))
      return false;
    if (!poweredOf(checkState))
      return false;
    return world.hasNeighborSignal(check) ||
           findPoweredRailSignal(world, check, checkState, forward,
                                 searchDepth + 1);
  };
  return sameRailWithPower({x, y, z}) ||
         (checkBelow && sameRailWithPower({x, y - 1, z}));
}

template <class W>
inline void detectorCheckPressed(W &world, Pos pos, const BlockState &state) {
  if (!fullSupport(world, pos.relative(Direction::Down)))
    return;
  bool wasPressed = poweredOf(state);
  Aabb search{pos.x + 0.2, double(pos.y), pos.z + 0.2, pos.x + 0.8,
              pos.y + 0.8, pos.z + 0.8};
  bool shouldBePressed = false;
  for (auto *entity : world.entitiesIn(search)) {
    if (RailWorldTraits<W>::isMinecart(entity)) {
      shouldBePressed = true;
      break;
    }
  }
  if (shouldBePressed != wasPressed) {
    auto next = state.with(PropertyKind::Powered,
                           shouldBePressed ? std::uint8_t{1} : std::uint8_t{0});
    world.setBlock(pos, next, 3);
    RailStateT<W> rail(world, pos, next);
    for (auto connection : rail.connections()) {
      auto connectionState = world.getBlock(connection);
      world.neighborChanged(connectionState, connection,
                            connectionState.block(), false);
    }
    world.updateNeighborsAt(pos, state.block());
    world.updateNeighborsAt(pos.relative(Direction::Down), state.block());
  }
  if (shouldBePressed)
    world.scheduleTick(pos, state.block(), 20);
  RailWorldTraits<W>::updateNeighbourForOutputSignal(world, pos, state.block());
}

template <class W>
inline void poweredUpdateState(W &world, Pos pos, const BlockState &state) {
  bool powered = poweredOf(state);
  bool shouldPower = world.hasNeighborSignal(pos) ||
                     findPoweredRailSignal(world, pos, state, true, 0) ||
                     findPoweredRailSignal(world, pos, state, false, 0);
  if (shouldPower != powered) {
    world.setBlock(pos,
                   state.with(PropertyKind::Powered,
                              shouldPower ? std::uint8_t{1} : std::uint8_t{0}),
                   3);
    world.updateNeighborsAt(pos.relative(Direction::Down), state.block());
    if (railShapeIsSlope(railShapeOf(state)))
      world.updateNeighborsAt(pos.relative(Direction::Up), state.block());
  }
}

} // namespace detail

template <class W>
inline bool railCanSurviveT(W &world, Pos pos, const BlockState &) {
  return detail::fullSupport(world, pos.relative(Direction::Down));
}

template <class W>
inline void railOnPlaceT(W &world, Pos pos, const BlockState &state,
                         const BlockState &oldState, bool movedByPiston) {
  if (detail::sameRailType(oldState, state))
    return;
  auto updated = detail::updateDir(world, pos, state, true);
  if (railIsStraight(updated)) {
    world.neighborChanged(updated, pos, updated.block(), movedByPiston);
    if (updated.is(Blocks::DETECTOR_RAIL))
      detail::detectorCheckPressed(world, pos, updated);
  }
}

template <class W>
inline void railNeighborChangedT(W &world, Pos pos, const BlockState &state,
                                 const BlockRef &sourceBlock,
                                 bool movedByPiston = false) {
  if (!detail::sameRailType(world.getBlock(pos), state))
    return;
  auto shape = railShapeOf(state);
  if (detail::shouldBeRemoved(world, pos, shape)) {
    RailWorldTraits<W>::dropBlockLoot(world, pos, state);
    world.removeBlock(pos, movedByPiston);
    return;
  }
  if (state.is(Blocks::RAIL)) {
    if (const Block *srcBlock = sourceBlock.block();
        srcBlock &&
        RailWorldTraits<W>::isSignalSource(world, srcBlock->defaultState()) &&
        detail::RailStateT<W>(world, pos, state).countPotentialConnections() ==
            3)
      detail::updateDir(world, pos, state, false);
  } else if (!state.is(Blocks::DETECTOR_RAIL)) {
    detail::poweredUpdateState(world, pos, state);
  }
}

template <class W>
inline void railAffectNeighborsAfterRemovalT(W &world, Pos pos,
                                             const BlockState &state,
                                             bool movedByPiston) {
  if (movedByPiston)
    return;
  if (railShapeIsSlope(railShapeOf(state)))
    world.updateNeighborsAt(pos.relative(Direction::Up), state.block());
  if (railIsStraight(state)) {
    world.updateNeighborsAt(pos, state.block());
    world.updateNeighborsAt(pos.relative(Direction::Down), state.block());
  }
}

template <class W>
inline void railScheduledTickT(W &world, Pos pos, const BlockState &state) {
  if (state.is(Blocks::DETECTOR_RAIL) && poweredOf(state))
    detail::detectorCheckPressed(world, pos, state);
}

template <class W, class E>
inline void railEntityInsideT(W &world, Pos pos, const BlockState &state,
                              E &entity) {
  if (state.is(Blocks::DETECTOR_RAIL) && !poweredOf(state) &&
      RailWorldTraits<W>::isMinecart(&entity))
    detail::detectorCheckPressed(world, pos, state);
}

} // namespace rail_core
} // namespace tuff
