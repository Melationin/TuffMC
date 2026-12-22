#pragma once
// 共享 26.1 红石核心模拟包（零 World / Entity / Random / tuff_core 依赖）：
// 通过 C++20 `RedstoneCoreWorld` 概念统一抽象宿主世界（完整 `World` 与独立
// `FixedGridWorld` 共用同一份红石块、红石灯与观察者实现），消除双端逻辑漂移。
#include "tuff/core/pos.hpp"
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/block_mutation.hpp"
#include "tuff/simulation/neighbor_updater.hpp"
#include "tuff/world/block/block.hpp"

#include <concepts>
#include <cstdint>
#include <optional>
#include <utility>

namespace tuff::redstone_core {

template <class W>
concept RedstoneCoreWorld = requires(
    W &world, const W &constWorld, const Pos pos, const BlockState &state,
    const Block &block, const int flags, const int delay,
    const std::optional<Direction> skip) {
  { world.setBlock(pos, state, flags) } -> std::convertible_to<bool>;
  { world.hasScheduledTick(pos, block) } -> std::convertible_to<bool>;
  world.scheduleTick(pos, block, delay);
  world.neighborChanged(pos, block);
  world.updateNeighborsAt(pos, block, skip);
  { constWorld.hasNeighborSignal(pos) } -> std::convertible_to<bool>;
};

namespace detail {
[[nodiscard]] inline Direction
directionOf(const BlockState &state, Direction fallback = Direction::North) {
  return static_cast<Direction>(
      facingOf(state, static_cast<Facing>(fallback)));
}
} // namespace detail

template <RedstoneCoreWorld W>
inline bool redstoneBlockIsSignalSource(const W &, const BlockState &) {
  return true;
}

template <RedstoneCoreWorld W>
inline int redstoneBlockGetSignal(const W &, Pos, const BlockState &,
                                  Direction) {
  return 15;
}

template <RedstoneCoreWorld W>
inline void redstoneLampNeighborChanged(W &world, const Pos p,
                                        const BlockState &state,
                                        const BlockRef &, bool) {
  const bool lit = litOf(state);
  if (lit != std::as_const(world).hasNeighborSignal(p)) {
    if (lit) {
      const Block &block = state.block();
      const int delay = 4;
      world.scheduleTick(p, block, delay);
    } else {
      const BlockState next = state.with(PropertyKind::Lit, std::uint8_t{1});
      const int flags = BlockUpdateFlags::kClients;
      world.setBlock(p, next, flags);
    }
  }
}

template <RedstoneCoreWorld W>
inline void redstoneLampTick(W &world, const Pos pos, const BlockState &s) {
  if (litOf(s) && !std::as_const(world).hasNeighborSignal(pos)) {
    const BlockState next = s.with(PropertyKind::Lit, std::uint8_t{0});
    const int flags = BlockUpdateFlags::kClients;
    world.setBlock(pos, next, flags);
  }
}

template <RedstoneCoreWorld W>
inline void observerNotify(W &world, const Pos p, const BlockState &s) {
  const Direction d = detail::directionOf(s, Direction::South);
  const Pos q = p.relative(opposite(d));
  const Block &block = s.block();
  const std::optional<Direction> skip{d};
  world.neighborChanged(q, block);
  world.updateNeighborsAt(q, block, skip);
}

template <RedstoneCoreWorld W>
inline void observerOnPlace(W &world, const Pos p, const BlockState &state,
                            const BlockState &oldState, bool) {
  const Block &block = state.block();
  if (!oldState.sameBlock(state) && poweredOf(state) &&
      !world.hasScheduledTick(p, block)) {
    const BlockState next =
        state.with(PropertyKind::Powered, std::uint8_t{0});
    const int flags =
        BlockUpdateFlags::kClients | BlockUpdateFlags::kKnownShape;
    world.setBlock(p, next, flags);
    observerNotify<W>(world, p, next);
  }
}

template <RedstoneCoreWorld W>
inline void observerAffectRemoval(W &world, const Pos p,
                                  const BlockState &state, bool) {
  const Block &block = state.block();
  if (poweredOf(state) && world.hasScheduledTick(p, block)) {
    const BlockState unpowered =
        state.with(PropertyKind::Powered, std::uint8_t{0});
    observerNotify<W>(world, p, unpowered);
  }
}

template <RedstoneCoreWorld W>
inline BlockState observerUpdateShape(W &world, const Pos p,
                                      const BlockState &state,
                                      Direction direction, Pos,
                                      const BlockState &) {
  const Block &block = state.block();
  if (detail::directionOf(state, Direction::South) == direction &&
      !poweredOf(state) && !world.hasScheduledTick(p, block)) {
    const int delay = 2;
    world.scheduleTick(p, block, delay);
  }
  return state;
}

template <RedstoneCoreWorld W>
inline void observerTick(W &world, const Pos pos, const BlockState &s) {
  const bool on = poweredOf(s);
  const BlockState next =
      s.with(PropertyKind::Powered, on ? std::uint8_t{0} : std::uint8_t{1});
  const int flags = BlockUpdateFlags::kClients;
  world.setBlock(pos, next, flags);
  if (!on) {
    const Block &block = s.block();
    const int delay = 2;
    world.scheduleTick(pos, block, delay);
  }
  observerNotify<W>(world, pos, s);
}

template <RedstoneCoreWorld W>
inline bool observerIsSignalSource(const W &, const BlockState &) {
  return true;
}

template <RedstoneCoreWorld W>
inline int observerGetSignal(const W &, Pos, const BlockState &state,
                             Direction direction) {
  return (poweredOf(state) &&
          detail::directionOf(state, Direction::South) == direction)
             ? 15
             : 0;
}

// Native blocks store updates and signals separately. Host tables
// embed both records in one entry. Only touch slots owned by this family.
template <RedstoneCoreWorld W, class... Args>
inline bool bindRedstoneCore(const Block &block,
                             BlockUpdateCallbacks<W, Args...> &updates,
                             BlockSignalCallbacks<W> &signals) {
  if (&block == &Blocks::REDSTONE_BLOCK) {
    signals.isSignalSource = &redstoneBlockIsSignalSource<W>;
    signals.getSignal = &redstoneBlockGetSignal<W>;
  } else if (&block == &Blocks::REDSTONE_LAMP) {
    updates.neighborChanged = &redstoneLampNeighborChanged<W>;
    updates.tick = [](W &world, Pos pos, const BlockState &state, Args...) {
      redstoneLampTick(world, pos, state);
    };
  } else if (&block == &Blocks::OBSERVER) {
    updates.onPlace = &observerOnPlace<W>;
    updates.affectNeighborsAfterRemoval = &observerAffectRemoval<W>;
    updates.updateShape = &observerUpdateShape<W>;
    updates.tick = [](W &world, Pos pos, const BlockState &state, Args...) {
      observerTick(world, pos, state);
    };
    signals.isSignalSource = &observerIsSignalSource<W>;
    signals.getSignal = signals.getDirectSignal = &observerGetSignal<W>;
  } else {
    return false;
  }
  return true;
}

template <RedstoneCoreWorld W>
inline void registerRedstoneCorePack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::Strict) {
  for (const Block *block : {&Blocks::AIR, &Blocks::STONE, &Blocks::SMOOTH_STONE,
                             &Blocks::GLASS, &Blocks::DIRT}) {
    if (mode == BehaviourRegistrationMode::Strict)
      table.registerNoOverride(*block);
    else
      table.registerStaticIfUnavailable(*block);
  }
  for (const Block *block : {&Blocks::REDSTONE_BLOCK, &Blocks::REDSTONE_LAMP,
                             &Blocks::OBSERVER}) {
    auto entry = table.callbacksForRegistration(*block, mode);
    bindRedstoneCore(*block, entry, entry);
    table.registerBlock(*block, entry, mode);
  }
}

} // namespace tuff::redstone_core
