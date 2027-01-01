#pragma once
#include "tuff/simulation/containers/production_decision.hpp"
// Templated 26.1 Crafter engine, orientation placement, redstone edge
// triggering, item dispensing, crafting tick & server-tick cooldown reset
// (zero World / Entity / BlockEntity / tuff_core dependencies): shared
// identically by `World` and `FixedGridWorld`.
#include "tuff/core/pos.hpp"
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/dispenser_core.hpp"
#include "tuff/simulation/containers/hopper_core.hpp"
#include "tuff/simulation/containers/storage_blocks_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::sim {

inline constexpr int kLevelEventSoundCrafterCraft = 1049;
inline constexpr int kLevelEventSoundCrafterFail = 1050;
inline constexpr int kLevelEventParticlesShootWhiteSmoke = 2010;

struct SimCraftingMatch {
  ItemStack result;
  std::vector<ItemStack> remainders;
};

inline Direction crafterFrontDirectionSim(const BlockState &state) noexcept {
  const std::string_view ori = state.getView("orientation", "north_up");
  const auto sep = ori.find('_');
  return sep == std::string_view::npos ? Direction::North
                                       : directionFromString(ori.substr(0, sep));
}

namespace crafter_detail {

template <typename W, typename Traits>
inline std::optional<ItemStack>
tryCrafterInsertExtra(W &world, Pos targetPos, const ItemStack &remaining) {
  if constexpr (requires {
                  Traits::tryCrafterInsertExtra(world, targetPos, remaining);
                }) {
    return Traits::tryCrafterInsertExtra(world, targetPos, remaining);
  } else {
    return std::nullopt;
  }
}

template <typename W, typename Traits>
inline void emitCrafterCraftEvents(W &world, Pos pos, Direction dir) {
  if constexpr (requires { Traits::emitCrafterCraftEvents(world, pos, dir); }) {
    Traits::emitCrafterCraftEvents(world, pos, dir);
  }
}

template <typename W, typename Traits>
inline void emitCrafterFailEvent(W &world, Pos pos) {
  if constexpr (requires { Traits::emitCrafterFailEvent(world, pos); }) {
    Traits::emitCrafterFailEvent(world, pos);
  }
}

template <typename W, typename Traits>
inline int crafterAnalogAdapter(W &world, Pos pos, const BlockState &,
                                Direction) {
  if constexpr (requires { Traits::crafterAnalogSignal(world, pos); }) {
    return Traits::crafterAnalogSignal(world, pos);
  } else {
    return 0;
  }
}

} // namespace crafter_detail

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline BlockState crafterPlacementStateT(W &world, Pos pos,
                                         const BlockState &base,
                                         Direction primaryLookDir,
                                         Direction playerHorizontal) {
  const Direction front = opposite(primaryLookDir);
  Direction top = Direction::Up;
  if (front == Direction::Down)
    top = opposite(playerHorizontal);
  else if (front == Direction::Up)
    top = playerHorizontal;
  const std::string ori =
      (front == Direction::Down || front == Direction::Up)
          ? (std::string(directionName(front)) + "_" +
             std::string(directionName(top)))
          : (std::string(directionName(front)) + "_up");
  return base.with("orientation", ori)
      .with("triggered", world.hasNeighborSignal(pos) ? "true" : "false");
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void crafterOnPlaceT(W &world, Pos pos, const BlockState &state,
                            const BlockState &, bool) {
  Traits::ensureContainer(world, pos, state);
  if constexpr (requires {
                  Traits::setCrafterTriggered(
                      world, pos,
                      state.getView("triggered", "false") == "true");
                }) {
    Traits::setCrafterTriggered(world, pos,
                                state.getView("triggered", "false") == "true");
  }
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void crafterSetPlacedByT(W &world, Pos pos, const BlockState &state) {
  if (state.getView("triggered", "false") == "true")
    world.scheduleTick(pos, state.block(), 4);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void crafterAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                  bool) {
  Traits::updateNeighbourForOutputSignal(world, pos, state.block());
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void crafterNeighborChangedT(W &world, Pos pos, const BlockState &state,
                                    const BlockRef &, bool) {
  const bool shouldTrigger = world.hasNeighborSignal(pos);
  const bool isTriggered = state.getView("triggered", "false") == "true";
  if (shouldTrigger && !isTriggered) {
    world.scheduleTick(pos, state.block(), 4);
    world.setBlock(pos, state.with("triggered", "true"), 2);
    if constexpr (requires { Traits::setCrafterTriggered(world, pos, true); }) {
      Traits::setCrafterTriggered(world, pos, true);
    }
  } else if (!shouldTrigger && isTriggered) {
    world.setBlock(
        pos, state.with("triggered", "false").with("crafting", "false"), 2);
    if constexpr (requires { Traits::setCrafterTriggered(world, pos, false); }) {
      Traits::setCrafterTriggered(world, pos, false);
    }
  }
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void crafterDispenseItemT(W &world, Pos pos,
                                 typename Traits::CrafterHandle &crafter,
                                 const ItemStack &results,
                                 const BlockState &state) {
  (void)crafter;
  const Direction direction = crafterFrontDirectionSim(state);
  const Pos targetPos = pos.relative(direction);
  const BlockState targetState = world.getBlock(targetPos);
  ItemStack remaining = results;

  if (targetState.is(Blocks::COMPOSTER)) {
    if (!remaining.empty() && opposite(direction) == Direction::Up &&
        composterTryInsertItemT<W, Traits>(world, targetPos, targetState,
                                           remaining)) {
      --remaining.count;
      if (remaining.count <= 0)
        remaining = {};
    }
  } else if (typename Traits::ResolvedView into =
                 Traits::resolveView(world, targetPos);
             Traits::viewValid(into)) {
    Traits::viewUnpackLoot(world, into, /*skipCrafter=*/true);
    const bool targetIsCrafter =
        !Traits::viewHasSecond(into) &&
        Traits::viewKindAtSlot(into, 0) == ContainerKind::Crafter;
    if (targetIsCrafter ||
        remaining.count > containerEffectiveMaxStack(remaining)) {
      while (!remaining.empty()) {
        ItemStack copy = remaining;
        copy.count = 1;
        ItemStack left = addItemToResolvedT<W, Traits>(
            world, nullptr, into, std::move(copy), opposite(direction));
        if (!left.empty())
          break;
        --remaining.count;
      }
      if (remaining.count <= 0)
        remaining = {};
    } else {
      remaining = addItemToResolvedT<W, Traits>(
          world, nullptr, into, std::move(remaining), opposite(direction));
    }
  } else if (auto extra = crafter_detail::tryCrafterInsertExtra<W, Traits>(
                 world, targetPos, remaining)) {
    remaining = std::move(*extra);
  }

  if (!remaining.empty()) {
    spawnDefaultDispensedItemT<W, Traits>(world, pos, direction, remaining);
    crafter_detail::emitCrafterCraftEvents<W, Traits>(world, pos, direction);
  }
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void crafterTickT(W &world, Pos pos, const BlockState &state) {
  auto crafter = Traits::crafterAt(world, pos);
  if (!crafter)
    return;
  auto craft = productionDecision<Traits>();
  auto match = [&] {
    if constexpr (requires { Traits::matchCraftingRecipe(world, pos, *crafter, craft); })
      return Traits::matchCraftingRecipe(world, pos, *crafter, craft);
    else
      return Traits::matchCraftingRecipe(world, pos, *crafter);
  }();
  if (!match || match->result.empty()) {
    crafter_detail::emitCrafterFailEvent<W, Traits>(world, pos);
    return;
  }
  Traits::setCrafterCraftingTicksRemaining(*crafter, 6);
  world.setBlock(pos, state.with("crafting", "true"), 2);
  if (!Traits::isContainerStillAt(world, pos, *crafter))
    return;
  crafterDispenseItemT<W, Traits>(world, pos, *crafter, match->result, state);
  if (!Traits::isContainerStillAt(world, pos, *crafter))
    return;
  for (const ItemStack &rem : match->remainders) {
    if (!rem.empty()) {
      crafterDispenseItemT<W, Traits>(world, pos, *crafter, rem, state);
      if (!Traits::isContainerStillAt(world, pos, *crafter))
        return;
    }
  }
  for (int i = 0; i < 9; ++i) {
    const ItemStack &slotStack = Traits::crafterGetItem(*crafter, i);
    if (!slotStack.empty()) {
      ItemStack next = slotStack;
      --next.count;
      Traits::crafterSetItem(*crafter, i,
                             next.count > 0 ? next : ItemStack{});
    }
  }
  Traits::setCrafterChanged(world, *crafter);
  craft.finish(true);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void crafterServerTickT(W &world, Pos pos, const BlockState &state,
                               typename Traits::CrafterHandle &crafter) {
  const int remaining = Traits::crafterCraftingTicksRemaining(crafter) - 1;
  if (remaining >= 0) {
    Traits::setCrafterCraftingTicksRemaining(crafter, remaining);
    if (remaining == 0 && state.is(Blocks::CRAFTER) &&
        state.getView("crafting", "false") != "false") {
      world.setBlock(pos, state.with("crafting", "false"), 3);
    }
  }
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void registerCrafterBlockPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  auto beh = table.callbacksForRegistration(Blocks::CRAFTER, mode);
  beh.onPlace = &crafterOnPlaceT<W, Traits>;
  beh.affectNeighborsAfterRemoval = &crafterAffectRemovalT<W, Traits>;
  beh.neighborChanged = &crafterNeighborChangedT<W, Traits>;
  beh.tick = &crafterTickT<W, Traits>;
  beh.getAnalogOutputSignal = &crafter_detail::crafterAnalogAdapter<W, Traits>;
  table.registerBlock(Blocks::CRAFTER, beh, mode);
}

} // namespace tuff::sim
