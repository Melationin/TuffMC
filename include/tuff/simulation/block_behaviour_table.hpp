#pragma once
// 外部三态方块模拟行为表（零 World/Entity/Random/ItemStack 依赖）：
// 将核心方块模拟回调按 `Block::index()` 存储在宿主侧平铺表中，明确区分
// `Unavailable`（未接入支持）、`NoOverride`（已支持且使用原版无覆写默认行为）
// 与 `Implemented`（已实现自定义行为回调）。
#include "tuff/core/pos.hpp"
#include "tuff/world/block/block.hpp"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace tuff {

enum class BehaviourSupport : std::uint8_t {
  Unavailable = 0,
  NoOverride = 1,
  Implemented = 2,
};

enum class BehaviourRegistrationMode : std::uint8_t {
  Strict = 0,
  AllowOverride = 1,
};

enum class UnavailableBehaviourPolicy : std::uint8_t {
  Throw = 0,
  Ignore = 1,
};

[[nodiscard]] const char *behaviourSupportName(BehaviourSupport support) noexcept;

template <class W> struct BlockSimulationBehaviours {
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
  using ScheduledTickFn = void (*)(W &world, Pos pos, const BlockState &state);
  using BlockEventFn = bool (*)(W &world, Pos pos, const BlockState &state,
                                int type, int data);
  using IsSignalSourceFn = bool (*)(const W &world, const BlockState &state);
  using GetSignalFn = int (*)(const W &world, Pos pos, const BlockState &state,
                              Direction direction);
  using GetDirectSignalFn = int (*)(const W &world, Pos pos,
                                    const BlockState &state,
                                    Direction direction);
  using GetAnalogOutputSignalFn = int (*)(W &world, Pos pos,
                                          const BlockState &state,
                                          Direction direction);

  OnPlaceFn onPlace = nullptr;
  AffectRemovalFn affectNeighborsAfterRemoval = nullptr;
  NeighborChangedFn neighborChanged = nullptr;
  UpdateShapeFn updateShape = nullptr;
  UpdateIndirectNeighbourShapesFn updateIndirectNeighbourShapes = nullptr;
  ScheduledTickFn tick = nullptr;
  BlockEventFn triggerEvent = nullptr;
  IsSignalSourceFn isSignalSource = nullptr;
  GetSignalFn getSignal = nullptr;
  GetDirectSignalFn getDirectSignal = nullptr;
  GetAnalogOutputSignalFn getAnalogOutputSignal = nullptr;
  BehaviourSupport support = BehaviourSupport::Unavailable;

  [[nodiscard]] constexpr bool hasAnyCallback() const noexcept {
    return onPlace != nullptr || affectNeighborsAfterRemoval != nullptr ||
           neighborChanged != nullptr || updateShape != nullptr ||
           updateIndirectNeighbourShapes != nullptr || tick != nullptr ||
           triggerEvent != nullptr || isSignalSource != nullptr ||
           getSignal != nullptr || getDirectSignal != nullptr ||
           getAnalogOutputSignal != nullptr;
  }
};

template <class W> class BlockBehaviourTable {
public:
  BlockBehaviourTable() = default;
  BlockBehaviourTable(const BlockBehaviourTable &) = default;
  BlockBehaviourTable(BlockBehaviourTable &&) noexcept = default;

  BlockBehaviourTable &operator=(const BlockBehaviourTable &other) {
    if (this == &other) {
      return *this;
    }
    if (finalized_) {
      throw std::logic_error(
          "BlockBehaviourTable::operator= cannot overwrite a finalized table");
    }
    entries_ = other.entries_;
    finalized_ = other.finalized_;
    return *this;
  }

  BlockBehaviourTable &operator=(BlockBehaviourTable &&other) {
    if (this == &other) {
      return *this;
    }
    if (finalized_) {
      throw std::logic_error(
          "BlockBehaviourTable::operator= cannot overwrite a finalized table");
    }
    entries_ = std::move(other.entries_);
    finalized_ = other.finalized_;
    other.finalized_ = false;
    return *this;
  }

  void registerNoOverride(const Block &block) {
    if (finalized_) {
      throw std::logic_error(
          "BlockBehaviourTable::registerNoOverride called after finalize()");
    }
    const std::uint32_t rawIdx = block.index();
    const std::size_t idx = static_cast<std::size_t>(rawIdx);
    if (idx < entries_.size() &&
        entries_[idx].support == BehaviourSupport::Implemented) {
      throw std::logic_error(
          "BlockBehaviourTable::registerNoOverride conflicts with Implemented "
          "block: " +
          block.name());
    }
    ensureCapacityForIndex(rawIdx);
    BlockSimulationBehaviours<W> clean{};
    clean.support = BehaviourSupport::NoOverride;
    entries_[idx] = clean;
  }

  // 注册某方块的模拟行为条目。注意 `behaviours.support` 在注册时始终由
  // `behaviours.hasAnyCallback()` 自动推导（有任意回调 -> `Implemented`，全空 -> `NoOverride`）；
  // 如需清回 `Unavailable`，请显式调用 `markUnavailable()`。
  void registerBlock(
      const Block &block, BlockSimulationBehaviours<W> behaviours,
      BehaviourRegistrationMode mode = BehaviourRegistrationMode::Strict) {
    if (finalized_) {
      throw std::logic_error(
          "BlockBehaviourTable::registerBlock called after finalize()");
    }
    const bool hasCallbacks = behaviours.hasAnyCallback();
    behaviours.support = hasCallbacks ? BehaviourSupport::Implemented
                                      : BehaviourSupport::NoOverride;
    const std::uint32_t rawIdx = block.index();
    const std::size_t idx = static_cast<std::size_t>(rawIdx);
    if (mode == BehaviourRegistrationMode::Strict && idx < entries_.size() &&
        entries_[idx].support == BehaviourSupport::Implemented) {
      throw std::logic_error(
          "BlockBehaviourTable::registerBlock duplicate registration in Strict "
          "mode for: " +
          block.name());
    }
    ensureCapacityForIndex(rawIdx);
    entries_[idx] = behaviours;
  }

  void markUnavailable(const Block &block) {
    if (finalized_) {
      throw std::logic_error(
          "BlockBehaviourTable::markUnavailable called after finalize()");
    }
    const std::size_t idx = block.index();
    if (idx < entries_.size()) {
      entries_[idx] = BlockSimulationBehaviours<W>{};
    }
  }

  void finalize() noexcept { finalized_ = true; }

  [[nodiscard]] bool isFinalized() const noexcept { return finalized_; }

  [[nodiscard]] std::size_t capacity() const noexcept {
    return entries_.size();
  }

  [[nodiscard]] std::size_t supportedCount() const noexcept {
    std::size_t count = 0;
    for (const auto &entry : entries_) {
      if (entry.support != BehaviourSupport::Unavailable) {
        ++count;
      }
    }
    return count;
  }

  [[nodiscard]] std::size_t implementedCount() const noexcept {
    std::size_t count = 0;
    for (const auto &entry : entries_) {
      if (entry.support == BehaviourSupport::Implemented) {
        ++count;
      }
    }
    return count;
  }

  // 返回条目引用：在 `finalize()` 之前若继续注册触发底层 `vector` 扩容，引用可能失效；
  // `finalize()` 后不再扩容，引用在对象生命周期内保持稳定。
  [[nodiscard]] const BlockSimulationBehaviours<W> &
  entryFor(const Block &block) const noexcept {
    const std::size_t idx = block.index();
    return idx < entries_.size() ? entries_[idx] : unavailableEntry();
  }

  [[nodiscard]] BehaviourSupport supportOf(const Block &block) const noexcept {
    return entryFor(block).support;
  }

  [[nodiscard]] bool isSupported(const Block &block) const noexcept {
    return supportOf(block) != BehaviourSupport::Unavailable;
  }

  void requireSupported(const Block &block) const {
    if (!isSupported(block)) {
      throw std::logic_error("BlockBehaviourTable: behaviour unavailable for " +
                             block.name());
    }
  }

  void onPlace(
      W &world, Pos pos, const BlockState &state, const BlockState &oldState,
      bool movedByPiston,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    if (entry.support == BehaviourSupport::Implemented &&
        entry.onPlace != nullptr) {
      entry.onPlace(world, pos, state, oldState, movedByPiston);
    }
  }

  void affectNeighborsAfterRemoval(
      W &world, Pos pos, const BlockState &state, bool movedByPiston,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    if (entry.support == BehaviourSupport::Implemented &&
        entry.affectNeighborsAfterRemoval != nullptr) {
      entry.affectNeighborsAfterRemoval(world, pos, state, movedByPiston);
    }
  }

  void neighborChanged(
      W &world, Pos pos, const BlockState &state, const BlockRef &source,
      bool movedByPiston,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    if (entry.support == BehaviourSupport::Implemented &&
        entry.neighborChanged != nullptr) {
      entry.neighborChanged(world, pos, state, source, movedByPiston);
    }
  }

  [[nodiscard]] BlockState updateShape(
      W &world, Pos pos, const BlockState &state, Direction direction,
      Pos neighborPos, const BlockState &neighbor,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    if (entry.support == BehaviourSupport::Implemented &&
        entry.updateShape != nullptr) {
      return entry.updateShape(world, pos, state, direction, neighborPos,
                               neighbor);
    }
    return state;
  }

  void updateIndirectNeighbourShapes(
      W &world, Pos pos, const BlockState &state, int flags, int limit,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    if (entry.support == BehaviourSupport::Implemented &&
        entry.updateIndirectNeighbourShapes != nullptr) {
      entry.updateIndirectNeighbourShapes(world, pos, state, flags, limit);
    }
  }

  void tick(
      W &world, Pos pos, const BlockState &state,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    if (entry.support == BehaviourSupport::Implemented && entry.tick != nullptr) {
      entry.tick(world, pos, state);
    }
  }

  [[nodiscard]] bool triggerEvent(
      W &world, Pos pos, const BlockState &state, int type, int data,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    return entry.support == BehaviourSupport::Implemented &&
           entry.triggerEvent != nullptr &&
           entry.triggerEvent(world, pos, state, type, data);
  }

  [[nodiscard]] bool isSignalSource(
      const W &world, const BlockState &state,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    return entry.support == BehaviourSupport::Implemented &&
           entry.isSignalSource != nullptr &&
           entry.isSignalSource(world, state);
  }

  [[nodiscard]] int getSignal(
      const W &world, Pos pos, const BlockState &state, Direction direction,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    return (entry.support == BehaviourSupport::Implemented &&
            entry.getSignal != nullptr)
               ? entry.getSignal(world, pos, state, direction)
               : 0;
  }

  [[nodiscard]] int getDirectSignal(
      const W &world, Pos pos, const BlockState &state, Direction direction,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    return (entry.support == BehaviourSupport::Implemented &&
            entry.getDirectSignal != nullptr)
               ? entry.getDirectSignal(world, pos, state, direction)
               : 0;
  }

  [[nodiscard]] bool hasAnalogOutputSignal(const Block &block) const noexcept {
    const auto &entry = entryFor(block);
    return entry.support == BehaviourSupport::Implemented &&
           entry.getAnalogOutputSignal != nullptr;
  }

  [[nodiscard]] int getAnalogOutputSignal(
      W &world, Pos pos, const BlockState &state, Direction direction,
      UnavailableBehaviourPolicy policy = UnavailableBehaviourPolicy::Throw) const {
    const auto &entry = resolveForDispatch(state.block(), policy);
    return (entry.support == BehaviourSupport::Implemented &&
            entry.getAnalogOutputSignal != nullptr)
               ? entry.getAnalogOutputSignal(world, pos, state, direction)
               : 0;
  }

private:
  void ensureCapacityForIndex(std::uint32_t rawIdx) {
    const std::size_t idx = static_cast<std::size_t>(rawIdx);
    if (idx >= entries_.max_size()) {
      throw std::length_error(
          "BlockBehaviourTable: block index exceeds container capacity");
    }
    const std::size_t required = idx + 1;
    if (required > entries_.size()) {
      entries_.resize(required);
    }
  }

  static const BlockSimulationBehaviours<W> &unavailableEntry() noexcept {
    static const BlockSimulationBehaviours<W> kUnavailable{};
    return kUnavailable;
  }

  const BlockSimulationBehaviours<W> &
  resolveForDispatch(const Block &block,
                     UnavailableBehaviourPolicy policy) const {
    const auto &entry = entryFor(block);
    if (entry.support == BehaviourSupport::Unavailable &&
        policy == UnavailableBehaviourPolicy::Throw) {
      throw std::logic_error("BlockBehaviourTable: behaviour unavailable for " +
                             block.name());
    }
    return entry;
  }

  std::vector<BlockSimulationBehaviours<W>> entries_{};
  bool finalized_ = false;
};

} // namespace tuff
