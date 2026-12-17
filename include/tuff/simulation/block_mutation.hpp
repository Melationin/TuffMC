#pragma once
// 原版 26.1 `Level.setBlock` / `LevelChunk.setBlockState` / `BlockBehaviour.updateOrDestroy`
// 状态写入与同步级联编排（零 World/Entity/玩法头依赖）。
#include "tuff/core/pos.hpp"
#include "tuff/simulation/neighbor_updater.hpp"
#include "tuff/world/block/block.hpp"

#include <concepts>
#include <cstdint>
#include <optional>
#include <utility>

namespace tuff {

// 精确对齐 MC Java 26.1 `Block.UPDATE_*` 位标志定义。
namespace BlockUpdateFlags {
inline constexpr int kNeighbors = 1;
inline constexpr int kClients = 2;
inline constexpr int kInvisible = 4;
inline constexpr int kImmediate = 8;
inline constexpr int kKnownShape = 16;
inline constexpr int kSuppressDrops = 32;
inline constexpr int kMovedByPiston = 64;
inline constexpr int kSkipShapeUpdateOnWire = 128;
inline constexpr int kSkipBlockEntitySideEffects = 256;
inline constexpr int kSkipOnPlace = 512;

inline constexpr int kNone = kInvisible;
inline constexpr int kAll = kNeighbors | kClients;
inline constexpr int kAllImmediate = kAll | kImmediate;
inline constexpr int kShapeCascadeMask = ~(kNeighbors | kSuppressDrops);
} // namespace BlockUpdateFlags

[[nodiscard]] int normalizeShapeCascadeFlags(int flags) noexcept;

template <class Hooks>
concept BlockMutationHooks = requires(
    Hooks &hooks, const Pos pos, const BlockState &state,
    const BlockState &oldState, const Block &block, const int flags,
    const int limit, const bool movedByPiston) {
  { hooks.writeBlockState(pos, state) } -> std::same_as<std::optional<BlockState>>;
  { hooks.getBlock(pos) } -> std::same_as<BlockState>;
  hooks.onBlockReplaced(pos, oldState, state, flags);
  hooks.affectNeighborsAfterRemoval(pos, oldState, movedByPiston);
  hooks.onBlockWriteCommitted(pos, oldState, state, flags);
  hooks.onPlace(pos, state, oldState, movedByPiston);
  hooks.onPostPlace(pos, oldState, state, flags);
  hooks.notifyBlockChanged(pos, state, flags);
  hooks.updateNeighborsAt(pos, block);
  hooks.updateNeighbourForOutputSignal(pos, block);
  hooks.updateIndirectNeighbourShapes(pos, state, flags, limit);
  hooks.updateNeighbourShapes(pos, state, flags, limit);
};

template <class Hooks>
concept UpdateOrDestroyHooks = requires(
    Hooks &hooks, const Pos pos, const BlockState &state, const int flags,
    const int limit) {
  { hooks.getBlock(pos) } -> std::same_as<BlockState>;
  hooks.destroyBlockFromShape(pos, state, flags, limit);
  hooks.setBlock(pos, state, flags, limit);
};

template <BlockMutationHooks Hooks>
bool executeSetBlock(Hooks &&hooks, const Pos pos, const BlockState state,
                     const int flags = BlockUpdateFlags::kAll,
                     const int limit = 512) {
  const std::optional<BlockState> oldOpt = hooks.writeBlockState(pos, state);
  if (!oldOpt) {
    return false;
  }
  const BlockState old = *oldOpt;
  const bool movedByPiston = (flags & BlockUpdateFlags::kMovedByPiston) != 0;

  hooks.onBlockReplaced(pos, old, state, flags);

  if ((!old.sameBlock(state) || state.block().isRail()) &&
      (flags &
       (BlockUpdateFlags::kNeighbors | BlockUpdateFlags::kMovedByPiston))) {
    if (!old.isAir()) {
      hooks.affectNeighborsAfterRemoval(pos, old, movedByPiston);
    }
  }

  if (!hooks.getBlock(pos).sameBlock(state)) {
    return false;
  }

  hooks.onBlockWriteCommitted(pos, old, state, flags);

  if (!(flags & BlockUpdateFlags::kSkipOnPlace)) {
    if (!state.isAir()) {
      hooks.onPlace(pos, state, old, movedByPiston);
    }
  }

  hooks.onPostPlace(pos, old, state, flags);

  if (hooks.getBlock(pos) == state) {
    if (flags & BlockUpdateFlags::kClients) {
      hooks.notifyBlockChanged(pos, state, flags);
    }
    if (flags & BlockUpdateFlags::kNeighbors) {
      hooks.updateNeighborsAt(pos, old.block());
      const bool hasAnalog = [&]() {
        if constexpr (requires { hooks.hasAnalogOutputSignal(state); }) {
          return hooks.hasAnalogOutputSignal(state);
        } else {
          return state.block().hasAnalogOutputSignal();
        }
      }();
      if (hasAnalog) {
        hooks.updateNeighbourForOutputSignal(pos, state.block());
      }
    }
    if (!(flags & BlockUpdateFlags::kKnownShape) && limit > 0) {
      const int shapeFlags = flags & BlockUpdateFlags::kShapeCascadeMask;
      const int nextLimit = limit - 1;
      hooks.updateIndirectNeighbourShapes(pos, old, shapeFlags, nextLimit);
      hooks.updateNeighbourShapes(pos, state, shapeFlags, nextLimit);
      hooks.updateIndirectNeighbourShapes(pos, state, shapeFlags, nextLimit);
    }
  }
  return true;
}

template <UpdateOrDestroyHooks Hooks>
void executeUpdateOrDestroy(Hooks &&hooks, const Pos pos,
                            const BlockState oldState,
                            const BlockState newState, const int flags,
                            const int limit) {
  if (oldState == newState) {
    return;
  }
  if (newState.isAir()) {
    const BlockState current = hooks.getBlock(pos);
    if (current.isAir()) {
      return;
    }
    hooks.destroyBlockFromShape(pos, current, flags, limit);
  } else {
    const int nextFlags = flags & ~BlockUpdateFlags::kSuppressDrops;
    hooks.setBlock(pos, newState, nextFlags, limit);
  }
}

} // namespace tuff
