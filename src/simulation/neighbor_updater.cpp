#include "tuff/simulation/neighbor_updater.hpp"

namespace tuff {

static_assert(kNeighborUpdateOrder[0] == Direction::West);
static_assert(kNeighborUpdateOrder[1] == Direction::East);
static_assert(kNeighborUpdateOrder[2] == Direction::Down);
static_assert(kNeighborUpdateOrder[3] == Direction::Up);
static_assert(kNeighborUpdateOrder[4] == Direction::North);
static_assert(kNeighborUpdateOrder[5] == Direction::South);

static_assert(kShapeUpdateOrder[0] == Direction::West);
static_assert(kShapeUpdateOrder[1] == Direction::East);
static_assert(kShapeUpdateOrder[2] == Direction::North);
static_assert(kShapeUpdateOrder[3] == Direction::South);
static_assert(kShapeUpdateOrder[4] == Direction::Down);
static_assert(kShapeUpdateOrder[5] == Direction::Up);

static_assert(sizeof(NeighborUpdateEntry::Kind) == 1);

NeighborUpdateEntry NeighborUpdateEntry::makeSimple(Pos pos,
                                                    const BlockRef &source) {
  NeighborUpdateEntry entry{};
  entry.kind = Kind::Simple;
  entry.pos = pos;
  entry.source = source;
  return entry;
}

NeighborUpdateEntry
NeighborUpdateEntry::makeFull(const BlockState &capturedState, Pos pos,
                              const BlockRef &source, bool movedByPiston) {
  NeighborUpdateEntry entry{};
  entry.kind = Kind::Full;
  entry.pos = pos;
  entry.source = source;
  entry.capturedState = capturedState;
  entry.movedByPiston = movedByPiston;
  return entry;
}

NeighborUpdateEntry
NeighborUpdateEntry::makeMulti(Pos pos, const BlockRef &source,
                               std::optional<Direction> skip) {
  NeighborUpdateEntry entry{};
  entry.kind = Kind::Multi;
  entry.pos = pos;
  entry.source = source;
  entry.skip = skip;
  return entry;
}

NeighborUpdateEntry NeighborUpdateEntry::makeShape(
    Pos pos, Direction direction, Pos neighborPos,
    const BlockState &neighborState, int flags, int limit) {
  NeighborUpdateEntry entry{};
  entry.kind = Kind::Shape;
  entry.pos = pos;
  entry.direction = direction;
  entry.neighborPos = neighborPos;
  entry.neighbor = neighborState;
  entry.flags = flags;
  entry.limit = limit;
  return entry;
}

CollectingNeighborUpdater::CollectingNeighborUpdater(int maxUpdates) noexcept
    : maxUpdates_(maxUpdates) {}

int CollectingNeighborUpdater::maxUpdates() const noexcept {
  return maxUpdates_;
}

void CollectingNeighborUpdater::setMaxUpdates(int maxUpdates) {
  if (running_) {
    throw std::logic_error(
        "CollectingNeighborUpdater::setMaxUpdates cannot be called while running");
  }
  maxUpdates_ = maxUpdates;
}

bool CollectingNeighborUpdater::isRunning() const noexcept { return running_; }

std::uint64_t CollectingNeighborUpdater::updateCount() const noexcept {
  return updateCount_;
}

} // namespace tuff
