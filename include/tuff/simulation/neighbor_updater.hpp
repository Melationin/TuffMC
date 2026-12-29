#pragma once
// 原版 26.1 `CollectingNeighborUpdater` 与邻居/形状更新顺序常量（零 World/Entity 依赖）：
// 仅依赖坐标、方块基础模型与标准库，通过 `NeighborUpdateHooks` 概念回调宿主世界。
#include "tuff/core/pos.hpp"
#include "tuff/world/block/block.hpp"

#include <array>
#include <concepts>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tuff {

// 严格复刻原版 `NeighborUpdater.UPDATE_ORDER`（西、东、下、上、北、南）。
inline constexpr std::array<Direction, 6> kNeighborUpdateOrder{
    Direction::West, Direction::East,  Direction::Down,
    Direction::Up,   Direction::North, Direction::South};

// 严格复刻原版 `BlockBehaviour.UPDATE_SHAPE_ORDER`（西、东、北、南、下、上）。
inline constexpr std::array<Direction, 6> kShapeUpdateOrder{
    Direction::West,  Direction::East, Direction::North,
    Direction::South, Direction::Down, Direction::Up};

struct NeighborUpdateEntry {
  enum class Kind : std::uint8_t { Simple, Full, Multi, Shape } kind = Kind::Simple;
  Pos pos{};
  // 更新队列条目仅保存源方块的轻量身份句柄（`BlockRef`），而非持有字符串拷贝。
  BlockRef source{};
  std::optional<Direction> skip{};
  std::uint8_t index = 0;
  Direction direction = Direction::Down;
  BlockState neighbor{};
  BlockState capturedState{};
  bool movedByPiston = false;
  Pos neighborPos{};
  int flags = 0;
  int limit = 0;

  static NeighborUpdateEntry makeSimple(Pos pos, const BlockRef &source);
  static NeighborUpdateEntry makeFull(const BlockState &capturedState, Pos pos,
                                        const BlockRef &source,
                                        bool movedByPiston);
  static NeighborUpdateEntry
  makeMulti(Pos pos, const BlockRef &source,
            std::optional<Direction> skip = std::nullopt);
  static NeighborUpdateEntry makeShape(Pos pos, Direction direction,
                                         Pos neighborPos,
                                         const BlockState &neighborState,
                                         int flags, int limit);
};

template <class Hooks>
concept NeighborUpdateHooks = requires(
    Hooks &hooks, const Pos pos, const BlockRef &source,
    const BlockState &capturedState, const bool movedByPiston,
    const Direction direction, const Pos neighborPos,
    const BlockState &neighborState, const int flags, const int limit) {
  hooks.executeSimpleNeighbor(pos, source);
  hooks.executeFullNeighbor(pos, capturedState, source, movedByPiston);
  hooks.executeShapeUpdate(pos, direction, neighborPos, neighborState, flags,
                           limit);
  hooks.onUpdateLimitExceeded(pos);
};

class CollectingNeighborUpdater {
#ifdef TUFF_CARPET
  using Count = std::int64_t; // max - remaining may be negative
#else
  using Count = std::uint64_t;
#endif
public:
#ifdef TUFF_CARPET
  // Only change the active chain. Keep its pending entries and reset on exit.
  void setRemainingUpdates(int remaining) noexcept {
    if (running_ && maxUpdates_ >= 0 && remaining >= 0)
      updateCount_ = static_cast<Count>(maxUpdates_) - remaining;
  }
#endif

  explicit CollectingNeighborUpdater(int maxUpdates = 1000000) noexcept;
  CollectingNeighborUpdater(const CollectingNeighborUpdater &) = delete;
  CollectingNeighborUpdater &
  operator=(const CollectingNeighborUpdater &) = delete;
  CollectingNeighborUpdater(CollectingNeighborUpdater &&) = delete;
  CollectingNeighborUpdater &operator=(CollectingNeighborUpdater &&) = delete;

  int maxUpdates() const noexcept;
  void setMaxUpdates(int maxUpdates);
  bool isRunning() const noexcept;
  std::uint64_t updateCount() const noexcept;

  template <NeighborUpdateHooks Hooks>
  void enqueue(Hooks &&hooks, NeighborUpdateEntry entry) {
    const bool wasRunning = running_;
    TopLevelGuard guard(*this, !wasRunning);

    const bool tooMany =
        maxUpdates_ >= 0 &&
        updateCount_ >= static_cast<Count>(maxUpdates_);
    const Count previousCount = updateCount_;
    if (updateCount_ < std::numeric_limits<Count>::max()) {
      ++updateCount_;
    }

    if (!tooMany) {
      if (wasRunning) {
        added_.push_back(std::move(entry));
      } else {
        stack_.push_back(std::move(entry));
      }
    } else if (maxUpdates_ >= 0 &&
               previousCount == static_cast<Count>(maxUpdates_)) {
      hooks.onUpdateLimitExceeded(entry.pos);
    }

    if (!wasRunning) {
      runUpdates(hooks);
    }
  }

  template <NeighborUpdateHooks Hooks>
  void simpleNeighborUpdate(Hooks &&hooks, Pos pos, const BlockRef &source) {
    enqueue(hooks, NeighborUpdateEntry::makeSimple(pos, source));
  }

  template <NeighborUpdateHooks Hooks>
  void fullNeighborUpdate(Hooks &&hooks, const BlockState &capturedState,
                          Pos pos, const BlockRef &source, bool movedByPiston) {
    enqueue(hooks, NeighborUpdateEntry::makeFull(capturedState, pos, source,
                                                 movedByPiston));
  }

  template <NeighborUpdateHooks Hooks>
  void multiNeighborUpdate(Hooks &&hooks, Pos pos, const BlockRef &source,
                           std::optional<Direction> skip = std::nullopt) {
    enqueue(hooks, NeighborUpdateEntry::makeMulti(pos, source, skip));
  }

  template <NeighborUpdateHooks Hooks>
  void shapeUpdate(Hooks &&hooks, Pos pos, Direction direction, Pos neighborPos,
                   const BlockState &neighborState, int flags, int limit) {
    enqueue(hooks, NeighborUpdateEntry::makeShape(pos, direction, neighborPos,
                                                  neighborState, flags, limit));
  }

  template <NeighborUpdateHooks Hooks>
  void updateNeighboursShape(Hooks &&hooks, Pos pos, const BlockState &state,
                             int flags, int limit) {
    for (Direction d : kShapeUpdateOrder) {
      shapeUpdate(hooks, pos.relative(d), opposite(d), pos, state, flags,
                  limit);
    }
  }

private:
  struct TopLevelGuard {
    CollectingNeighborUpdater &self;
    bool active = false;

    TopLevelGuard(CollectingNeighborUpdater &updater, bool isTopLevel) noexcept
        : self(updater), active(isTopLevel) {
      if (active) {
        self.running_ = true;
      }
    }

    ~TopLevelGuard() noexcept {
      if (active) {
        self.stack_.clear();
        self.added_.clear();
        self.updateCount_ = 0;
        self.running_ = false;
      }
    }

    TopLevelGuard(const TopLevelGuard &) = delete;
    TopLevelGuard &operator=(const TopLevelGuard &) = delete;
  };

  template <NeighborUpdateHooks Hooks> void runUpdates(Hooks &hooks) {
    while (!stack_.empty() || !added_.empty()) {
      for (auto it = added_.rbegin(); it != added_.rend(); ++it) {
        stack_.push_back(std::move(*it));
      }
      added_.clear();
      while (added_.empty() && !stack_.empty()) {
        const bool more = runNext(hooks, stack_.back());
        if (!more) {
          stack_.pop_back();
          break;
        }
      }
    }
  }

  template <NeighborUpdateHooks Hooks>
  bool runNext(Hooks &hooks, NeighborUpdateEntry &u) {
    switch (u.kind) {
    case NeighborUpdateEntry::Kind::Simple: {
      const Pos pos = u.pos;
      const BlockRef source = u.source;
      hooks.executeSimpleNeighbor(pos, source);
      return false;
    }
    case NeighborUpdateEntry::Kind::Full: {
      const Pos pos = u.pos;
      const BlockState capturedState = u.capturedState;
      const BlockRef source = u.source;
      const bool movedByPiston = u.movedByPiston;
      hooks.executeFullNeighbor(pos, capturedState, source, movedByPiston);
      return false;
    }
    case NeighborUpdateEntry::Kind::Multi: {
      while (u.index < 6 && u.skip &&
             kNeighborUpdateOrder[u.index] == *u.skip) {
        ++u.index;
      }
      if (u.index >= 6) {
        return false;
      }
      const Pos target = u.pos.relative(kNeighborUpdateOrder[u.index++]);
      const BlockRef source = u.source;
      while (u.index < 6 && u.skip &&
             kNeighborUpdateOrder[u.index] == *u.skip) {
        ++u.index;
      }
      const bool more = u.index < 6;
      hooks.executeSimpleNeighbor(target, source);
      return more;
    }
    case NeighborUpdateEntry::Kind::Shape: {
      const Pos pos = u.pos;
      const Direction direction = u.direction;
      const Pos neighborPos = u.neighborPos;
      const BlockState neighbor = u.neighbor;
      const int flags = u.flags;
      const int limit = u.limit;
      hooks.executeShapeUpdate(pos, direction, neighborPos, neighbor, flags,
                               limit);
      return false;
    }
    }
    return false;
  }

  int maxUpdates_ = 1000000;
  Count updateCount_ = 0;
  bool running_ = false;
  std::vector<NeighborUpdateEntry> stack_;
  std::vector<NeighborUpdateEntry> added_;
};

} // namespace tuff
