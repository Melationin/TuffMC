#pragma once

#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/piston_core.hpp"

namespace tuff::piston_core {

namespace detail {

inline bool fittingPistonBase(const BlockState &head,
                              const BlockState &base) noexcept {
  const bool sticky = pistonTypeOf(head) == PistonType::Sticky;
  return base.is(sticky ? Blocks::STICKY_PISTON : Blocks::PISTON) &&
         extendedOf(base) && facingOf(base) == facingOf(head);
}

inline bool supportsHead(const BlockState &head, const BlockState &base) {
  return fittingPistonBase(head, base) ||
         (base.is(Blocks::MOVING_PISTON) && facingOf(base) == facingOf(head));
}

} // namespace detail

// ---- Piston Base ----
template <class W>
inline void pistonOnPlace(W &world, Pos p, const BlockState &state,
                          const BlockState &oldState, bool) {
  pistonOnPlaceT(world, p, state, oldState);
}

template <class W>
inline void pistonNeighborChanged(W &world, Pos p, const BlockState &state,
                                  const BlockRef &, bool) {
  pistonNeighborChangedT(world, p, state);
}

template <class W>
inline bool pistonTriggerEvent(W &world, Pos p, const BlockState &state,
                               int type, int data) {
  return pistonBlockEventT(world, p, state, type, data);
}

// ---- Piston Head ----
template <class W>
inline void pistonHeadAffectRemoval(W &world, Pos p, const BlockState &state,
                                    bool) {
  const Pos q = p.relative(opposite(detail::facing(state)));
  if (detail::fittingPistonBase(state, world.getBlock(q))) {
    PistonWorldTraits<W>::dropBlockLoot(world, q, world.getBlock(q));
    world.setBlock(q, airState(), 3);
  }
}

template <class W>
inline void pistonHeadNeighborChanged(W &world, Pos p, const BlockState &state,
                                      const BlockRef &source, bool) {
  const Direction d = detail::facing(state);
  const Pos basePos = p.relative(opposite(d));
  const BlockState base = world.getBlock(basePos);
  if (detail::supportsHead(state, base)) {
    world.neighborChanged(basePos, source);
  }
}

template <class W>
inline BlockState pistonHeadUpdateShape(W &world, Pos, const BlockState &state,
                                        Direction direction, Pos neighborPos,
                                        const BlockState &) {
  if (opposite(direction) == detail::facing(state)) {
    const BlockState base = world.getBlock(neighborPos);
    if (!detail::supportsHead(state, base))
      return airState();
  }
  return state;
}

template <class W, class... Args>
inline void bindPiston(const Block &block, BlockUpdateCallbacks<W, Args...> &b) {
  if (&block == &Blocks::PISTON_HEAD) {
    b.affectNeighborsAfterRemoval = &pistonHeadAffectRemoval<W>;
    b.neighborChanged = &pistonHeadNeighborChanged<W>;
    b.updateShape = &pistonHeadUpdateShape<W>;
  } else if (&block == &Blocks::PISTON || &block == &Blocks::STICKY_PISTON) {
    b.onPlace = &pistonOnPlace<W>;
    b.neighborChanged = &pistonNeighborChanged<W>;
    b.triggerEvent = &pistonTriggerEvent<W>;
  }
}

template <class W>
inline void registerPistonPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::Strict) {
  if (mode == BehaviourRegistrationMode::Strict)
    table.registerNoOverride(Blocks::MOVING_PISTON);
  else
    table.registerStaticIfUnavailable(Blocks::MOVING_PISTON);
  for (const Block *block : {&Blocks::PISTON, &Blocks::STICKY_PISTON,
                             &Blocks::PISTON_HEAD}) {
    auto entry = table.callbacksForRegistration(*block, mode);
    bindPiston(*block, entry);
    table.registerBlock(*block, entry, mode);
  }
}

} // namespace tuff::piston_core
