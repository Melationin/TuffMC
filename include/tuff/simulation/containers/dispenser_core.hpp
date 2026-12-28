#pragma once
// Templated 26.1 Dispenser & Dropper engine, quasi-connectivity neighbor
// triggering, item ejection, fluid bucket handling, and core dispense
// behaviors (zero World / Entity / BlockEntity / tuff_core dependencies):
// shared identically by `World` and `FixedGridWorld`.
#ifdef TUFF_CARPET
#include "mods/carpet/redstone.hpp"
#endif
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/blocks/fire_core.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/hopper_core.hpp"
#include "tuff/simulation/containers/storage_blocks_core.hpp"
#include "tuff/simulation/fluid/fluid_flow_core.hpp"
#include "tuff/simulation/rail_core.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace tuff::sim {

inline constexpr int kLevelEventSoundDispenserDispense = 1000;
inline constexpr int kLevelEventSoundDispenserFail = 1001;
inline constexpr int kLevelEventParticlesShootSmoke = 2000;

namespace dispenser_detail {

template <typename W, typename Traits>
inline int randomNextInt(W &world, int bound) {
  if constexpr (requires { Traits::randomNextInt(world, bound); }) {
    return Traits::randomNextInt(world, bound);
  } else {
    return world.random.nextInt(bound);
  }
}

template <typename W, typename Traits>
inline double randomNextDouble(W &world) {
  if constexpr (requires { Traits::randomNextDouble(world); }) {
    return Traits::randomNextDouble(world);
  } else {
    return world.random.nextDouble();
  }
}

template <typename W, typename Traits>
inline double randomTriangle(W &world, double origin, double deviation) {
  return origin + deviation * (randomNextDouble<W, Traits>(world) -
                               randomNextDouble<W, Traits>(world));
}

template <typename W, typename Traits>
inline bool tntExplodes(const W &world) noexcept {
  if constexpr (requires { Traits::tntExplodes(world); }) {
    return Traits::tntExplodes(world);
  } else if constexpr (requires { world.rules.tntExplodes; }) {
    return world.rules.tntExplodes;
  } else {
    return true;
  }
}

template <typename W, typename Traits>
inline bool waterEvaporates(const W &world) noexcept {
  if constexpr (requires { Traits::waterEvaporates(world); }) {
    return Traits::waterEvaporates(world);
  } else if constexpr (requires { world.waterEvaporates(); }) {
    return world.waterEvaporates();
  } else {
    return false;
  }
}

template <typename W, typename Traits>
inline bool isBlockReplaceable(const W &world, const BlockState &state) {
  if constexpr (requires { Traits::isBlockReplaceable(world, state); }) {
    return Traits::isBlockReplaceable(world, state);
  } else {
    return state.block().metadata().replaceable;
  }
}

template <typename W, typename Traits>
inline bool faceSturdy(W &world, Pos pos, const BlockState &state,
                       Direction dir) {
  if constexpr (requires { Traits::faceSturdy(world, pos, state, dir); }) {
    return Traits::faceSturdy(world, pos, state, dir);
  } else {
    return tuff::faceSturdyT(world, pos, state, dir, SupportType::Full);
  }
}

template <typename W, typename Traits>
inline bool hasTag(const W &world, const BlockState &state, BlockTag tag) {
  if constexpr (requires { Traits::hasTag(world, state, tag); }) {
    return Traits::hasTag(world, state, tag);
  } else if constexpr (requires { world.hasTag(state, tag); }) {
    return world.hasTag(state, tag);
  } else {
    return false;
  }
}

template <typename W, typename Traits>
inline bool isBlockPlacementObstructedByEntity(W &world, Pos target) {
  if constexpr (requires {
                  Traits::isBlockPlacementObstructedByEntity(world, target);
                }) {
    return Traits::isBlockPlacementObstructedByEntity(world, target);
  } else {
    return false;
  }
}

template <typename W, typename Traits>
inline void emitDispenseEvents(W &world, Pos pos, Direction facing,
                               int soundEvent) {
  if constexpr (requires {
                  Traits::emitDispenseEvents(world, pos, facing, soundEvent);
                }) {
    Traits::emitDispenseEvents(world, pos, facing, soundEvent);
  }
}

template <typename W, typename Traits>
inline void logDispense(W &world, Pos pos, std::string_view kind,
                        std::string_view detail) {
  if constexpr (requires { Traits::logDispense(world, pos, kind, detail); }) {
    Traits::logDispense(world, pos, kind, detail);
  }
}

template <typename W, typename Traits>
inline void spawnDispensedItem(W &world, Pos pos, Vec3 spawnPos,
                               ItemStack stack, Vec3 motion) {
  if constexpr (requires {
                  Traits::spawnDispensedItem(world, pos, spawnPos,
                                             std::move(stack), motion);
                }) {
    Traits::spawnDispensedItem(world, pos, spawnPos, std::move(stack), motion);
  } else {
    Traits::spawnItemEntity(world, spawnPos, std::move(stack), motion);
  }
}

template <typename W, typename Traits>
inline void spawnDispensedTnt(W &world, Pos target) {
  if constexpr (requires { Traits::spawnDispensedTnt(world, target); }) {
    Traits::spawnDispensedTnt(world, target);
  }
}

template <typename W, typename Traits>
inline bool spawnDispensedMinecart(W &world, Vec3 cartPos, const Item &item,
                                   const ItemStack &stack) {
  if constexpr (requires {
                  Traits::spawnDispensedMinecart(world, cartPos, item, stack);
                }) {
    return Traits::spawnDispensedMinecart(world, cartPos, item, stack);
  } else {
    return false;
  }
}

template <typename W, typename Traits>
inline void onBucketFluidPlaced(W &world, Pos target, const Fluid &fluid) {
  if constexpr (requires { Traits::onBucketFluidPlaced(world, target, fluid); }) {
    Traits::onBucketFluidPlaced(world, target, fluid);
  }
}

template <typename W, typename Traits>
inline void onBucketFluidEvaporated(W &world, Pos target) {
  if constexpr (requires { Traits::onBucketFluidEvaporated(world, target); }) {
    Traits::onBucketFluidEvaporated(world, target);
  }
}

template <typename W, typename Traits>
inline void onFluidPickedUp(W &world, Pos pos, Pos target,
                            const Item &picked) {
  if constexpr (requires {
                  Traits::onFluidPickedUp(world, pos, target, picked);
                }) {
    Traits::onFluidPickedUp(world, pos, target, picked);
  }
}

template <typename W, typename Traits>
inline void hurtFlintAndSteel(W &world, ItemStack &stack) {
  if constexpr (requires { Traits::hurtFlintAndSteel(world, stack); }) {
    Traits::hurtFlintAndSteel(world, stack);
  } else {
    if (!stack.isDamageableItem())
      return;
    const int limit = stack.maxDamage();
    if (limit <= 0)
      return;
    const int nextDamage = std::clamp(stack.damageValue() + 1, 0, limit);
    if (nextDamage >= limit) {
      --stack.count;
      if (stack.count <= 0) {
        stack = {};
      } else {
        stack = withItemDamage(std::move(stack), 0);
      }
    } else {
      stack = withItemDamage(std::move(stack), nextDamage);
    }
  }
}

template <typename W, typename Traits>
inline bool isPortalPlacementAt(W &world, Pos target, Direction facing) {
  if constexpr (requires {
                  Traits::isPortalPlacementAt(world, target, facing);
                }) {
    return Traits::isPortalPlacementAt(world, target, facing);
  } else {
    return false;
  }
}

template <typename W, typename Traits>
inline void onFlintAndSteelPlacedFire(W &world, Pos pos,
                                      const BlockState &state, Pos target,
                                      bool soul) {
  if constexpr (requires {
                  Traits::onFlintAndSteelPlacedFire(world, pos, state, target,
                                                    soul);
                }) {
    Traits::onFlintAndSteelPlacedFire(world, pos, state, target, soul);
  }
}

template <typename W, typename Traits>
inline void onFlintAndSteelLitBlock(W &world, Pos pos, const BlockState &state,
                                    Pos target, const BlockState &targetState) {
  if constexpr (requires {
                  Traits::onFlintAndSteelLitBlock(world, pos, state, target,
                                                  targetState);
                }) {
    Traits::onFlintAndSteelLitBlock(world, pos, state, target, targetState);
  }
}

template <typename W, typename Traits>
inline void onFlintAndSteelIgnitedTnt(W &world, Pos pos) {
  if constexpr (requires { Traits::onFlintAndSteelIgnitedTnt(world, pos); }) {
    Traits::onFlintAndSteelIgnitedTnt(world, pos);
  }
}

template <typename W, typename Traits>
inline void onShulkerBoxDispensed(W &world, Pos pos, const BlockState &state,
                                  Pos target, const BlockState &placed,
                                  const ItemStack &stack) {
  if constexpr (requires {
                  Traits::onShulkerBoxDispensed(world, pos, state, target,
                                                placed, stack);
                }) {
    Traits::onShulkerBoxDispensed(world, pos, state, target, placed, stack);
  }
}

template <typename W, typename Traits>
inline void onDispenserFail(W &world, Pos pos, const BlockState &state) {
  if constexpr (requires { Traits::onDispenserFail(world, pos, state); }) {
    Traits::onDispenserFail(world, pos, state);
  }
}

template <typename W, typename Traits>
inline void onDropperFail(W &world, Pos pos) {
  if constexpr (requires { Traits::onDropperFail(world, pos); }) {
    Traits::onDropperFail(world, pos);
  }
}

template <typename W, typename Traits>
inline std::optional<bool> tryDropperInsertExtra(W &world, Pos targetPos,
                                                 Direction facing,
                                                 const ItemStack &single) {
  if constexpr (requires {
                  Traits::tryDropperInsertExtra(world, targetPos, facing,
                                                single);
                }) {
    return Traits::tryDropperInsertExtra(world, targetPos, facing, single);
  } else {
    return std::nullopt;
  }
}

template <typename W, typename Traits, typename DispenserHandle>
inline std::optional<ItemStack>
tryHostCustomDispense(W &world, Pos pos, const BlockState &state,
                      Direction facing, DispenserHandle &entity, int slot,
                      const Item &item, const ItemStack &stack) {
  if constexpr (requires {
                  Traits::tryHostCustomDispense(world, pos, state, facing,
                                                entity, slot, item, stack);
                }) {
    return Traits::tryHostCustomDispense(world, pos, state, facing, entity,
                                         slot, item, stack);
  } else {
    return std::nullopt;
  }
}

} // namespace dispenser_detail

// ---------------------------------------------------------------------------
// Slot Selection, Insertion & Ejection Helpers
// ---------------------------------------------------------------------------
template <typename W, typename Traits = ContainerWorldTraits<W>>
inline int dispenserGetRandomSlotItemsT(W &world,
                                        std::span<const ItemStack> items) {
  int chosen = -1;
  int seen = 1;
  for (int i = 0; i < static_cast<int>(items.size()); ++i) {
    if (!items[static_cast<std::size_t>(i)].empty() &&
        dispenser_detail::randomNextInt<W, Traits>(world, seen++) == 0) {
      chosen = i;
    }
  }
  return chosen;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline int dispenserGetRandomSlotT(W &world, ContainerInventory &inv) {
  return dispenserGetRandomSlotItemsT<W, Traits>(world, inv.items);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline int dispenserGetRandomSlotHandleT(
    W &world, typename Traits::DispenserHandle &entity) {
  Traits::unpackDispenserLoot(world, entity);
  int chosen = -1;
  int seen = 1;
  const int size = Traits::dispenserSize(entity);
  for (int i = 0; i < size; ++i) {
    if (!Traits::dispenserGetItem(entity, i).empty() &&
        dispenser_detail::randomNextInt<W, Traits>(world, seen++) == 0) {
      chosen = i;
    }
  }
  return chosen;
}

inline ItemStack dispenserInsertItemT(ContainerInventory &inv,
                                      ItemStack stack) {
  if (stack.empty())
    return {};
  ItemStack remaining = std::move(stack);
  const int maxS = inv.maxStackSize(remaining);
  for (int i = 0; i < inv.size() && !remaining.empty(); ++i) {
    const ItemStack &slot = inv.getItem(i);
    if (slot.empty() || slot.isSameItemSameComponents(remaining)) {
      const int currentCount = slot.empty() ? 0 : slot.count;
      const int transferCount = std::min(remaining.count, maxS - currentCount);
      if (transferCount > 0) {
        ItemStack next = slot.empty() ? remaining : slot;
        next.count = currentCount + transferCount;
        inv.setItem(i, next);
        remaining.count -= transferCount;
        if (remaining.count <= 0)
          remaining = {};
      }
    }
  }
  return remaining;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack
dispenserInsertItemHandleT(W &world, typename Traits::DispenserHandle &entity,
                           const ItemStack &stack) {
  if (stack.empty())
    return {};
  ItemStack remaining = stack;
  const int maxS = Traits::dispenserMaxStackSize(entity, remaining);
  const int size = Traits::dispenserSize(entity);
  bool changed = false;
  for (int i = 0; i < size && !remaining.empty(); ++i) {
    const ItemStack &slot = Traits::dispenserGetItem(entity, i);
    if (slot.empty() || slot.isSameItemSameComponents(remaining)) {
      const int currentCount = slot.empty() ? 0 : slot.count;
      const int transferCount = std::min(remaining.count, maxS - currentCount);
      if (transferCount > 0) {
        ItemStack next = slot.empty() ? remaining : slot;
        next.count = currentCount + transferCount;
        Traits::dispenserSetItem(entity, i, next);
        remaining.count -= transferCount;
        if (remaining.count <= 0)
          remaining = {};
        changed = true;
      }
    }
  }
  if (changed)
    Traits::setDispenserChanged(world, entity);
  return remaining;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void spawnDefaultDispensedItemT(W &world, Pos pos, Direction facing,
                                       ItemStack stack, int speed = 6) {
  if (stack.empty())
    return;
  const Pos step = Pos{}.relative(facing);
  // DispenserBlock.getDispensePosition: center + 0.7 * step.
  const double sx = pos.x + 0.5 + 0.7 * step.x;
  double sy = pos.y + 0.5 + 0.7 * step.y;
  const double sz = pos.z + 0.5 + 0.7 * step.z;
  if (facing == Direction::Up || facing == Direction::Down)
    sy -= 0.125;
  else
    sy -= 0.15625;
  const double pow =
      dispenser_detail::randomNextDouble<W, Traits>(world) * 0.1 + 0.2;
  const double deviation = 0.0172275 * speed;
  const Vec3 motion{
      dispenser_detail::randomTriangle<W, Traits>(world, step.x * pow,
                                                  deviation),
      dispenser_detail::randomTriangle<W, Traits>(world, 0.2, deviation),
      dispenser_detail::randomTriangle<W, Traits>(world, step.z * pow,
                                                  deviation),
  };
  const std::string_view itemId = stack.id();
  dispenser_detail::spawnDispensedItem<W, Traits>(world, pos, Vec3{sx, sy, sz},
                                                  std::move(stack), motion);
  dispenser_detail::logDispense<W, Traits>(world, pos, "dispense_item", itemId);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack defaultDispenseItemBehaviorT(W &world, Pos pos,
                                              Direction facing,
                                              ItemStack stack) {
  if (stack.empty())
    return stack;
  ItemStack split = stack;
  split.count = 1;
  --stack.count;
  spawnDefaultDispensedItemT<W, Traits>(world, pos, facing, std::move(split));
  dispenser_detail::emitDispenseEvents<W, Traits>(
      world, pos, facing, kLevelEventSoundDispenserDispense);
  return stack.count > 0 ? stack : ItemStack{};
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack consumeDispenseRemainderT(W &world, Pos pos, Direction facing,
                                           ContainerInventory &inv,
                                           ItemStack inputStack,
                                           const ItemStack &remainder,
                                           bool emitEvents = true) {
  --inputStack.count;
  if (inputStack.empty()) {
    if (emitEvents)
      dispenser_detail::emitDispenseEvents<W, Traits>(
          world, pos, facing, kLevelEventSoundDispenserDispense);
    return remainder;
  }
  ItemStack leftover = dispenserInsertItemT(inv, remainder);
  if (!leftover.empty())
    spawnDefaultDispensedItemT<W, Traits>(world, pos, facing,
                                          std::move(leftover));
  if (emitEvents)
    dispenser_detail::emitDispenseEvents<W, Traits>(
        world, pos, facing, kLevelEventSoundDispenserDispense);
  return inputStack;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack consumeDispenseRemainderHandleT(
    W &world, Pos pos, Direction facing,
    typename Traits::DispenserHandle &entity, ItemStack dispensed,
    const ItemStack &remainder, bool emitEvents = true) {
  --dispensed.count;
  if (dispensed.empty()) {
    if (emitEvents)
      dispenser_detail::emitDispenseEvents<W, Traits>(
          world, pos, facing, kLevelEventSoundDispenserDispense);
    return remainder;
  }
  if (!Traits::isContainerStillAt(world, pos, entity))
    return dispensed;
  ItemStack leftover =
      dispenserInsertItemHandleT<W, Traits>(world, entity, remainder);
  if (!leftover.empty())
    spawnDefaultDispensedItemT<W, Traits>(world, pos, facing,
                                          std::move(leftover));
  if (emitEvents)
    dispenser_detail::emitDispenseEvents<W, Traits>(
        world, pos, facing, kLevelEventSoundDispenserDispense);
  return dispensed;
}

// ---------------------------------------------------------------------------
// Core World-Decoupled Fluid Bucket Helpers
// ---------------------------------------------------------------------------
template <typename W, typename Traits = ContainerWorldTraits<W>,
          typename OnPlacedFn>
inline bool tryPlaceFluidFromBucketWithHookT(W &world, Pos target,
                                             const Fluid &fluid,
                                             OnPlacedFn &&onPlaced) {
  if (!world.isLoaded(target))
    return false;
  const bool isWater = fluid.isSame(Fluids::water());
  const BlockState s = world.getBlock(target);
  const bool canContainer =
      isWater && s.block().isLiquidContainer() &&
      s.block().isWaterloggedHost() &&
      fluid_sim::canPlaceLiquid(s, Fluids::water());
  const bool mayReplace =
      dispenser_detail::isBlockReplaceable<W, Traits>(world, s) ||
      !blocksMotion(s);
  const bool canPlaceFluidInsideBlock =
      s.isAir() || mayReplace || canContainer;
  if (!canPlaceFluidInsideBlock)
    return false;
  if (isWater && dispenser_detail::waterEvaporates<W, Traits>(world)) {
    dispenser_detail::onBucketFluidEvaporated<W, Traits>(world, target);
    return true;
  }
  if (canContainer) {
    // BucketItem.emptyContents consumes the bucket even if an eligible
    // container is already waterlogged. Only placeLiquid schedules fluid.
    fluid_sim::placeLiquidT(world, target, s,
                            FluidState(Fluids::water(), 8, false));
    onPlaced();
    return true;
  }
  if (!s.isAir() && !isLiquidBlock(s))
    world.updateOrDestroy(target, s, airState(), 3, 512);
  const BlockState legacy =
      fluid.createLegacyBlock(FluidState(fluid, 8, false));
  if (world.setBlock(target, legacy, 3) || fluidStateOf(s).isSource()) {
    onPlaced();
    return true;
  }
  return false;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool tryPlaceFluidFromBucketT(W &world, Pos target, const Fluid &fluid) {
  return tryPlaceFluidFromBucketWithHookT<W, Traits>(
      world, target, fluid,
      [&]() { dispenser_detail::onBucketFluidPlaced<W, Traits>(world, target, fluid); });
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline const Item *tryPickupFluidWithBucketT(W &world, Pos target) {
  if (!world.isLoaded(target))
    return nullptr;
  const BlockState state = world.getBlock(target);
  if (state.is(Blocks::BUBBLE_COLUMN)) {
    world.setBlock(target, airState(), 11);
    return &Items::WATER_BUCKET;
  }
  if (state.block().isLiquidContainer() && state.block().isWaterloggedHost() &&
      waterloggedOf(state)) {
    world.setBlock(target, state.with(PropertyKind::Waterlogged, std::uint8_t{0}),
                   3);
    return itemByName(Fluids::water().bucketItem());
  }
  if (isLiquidBlock(state)) {
    const FluidState fluid = fluidStateOf(state);
    if (fluid.isSource() && !fluid.isEmpty()) {
      const std::string &bucketId = fluid.getType().bucketItem();
      if (const Item *bucket = itemByName(bucketId)) {
        world.setBlock(target, airState(), 3);
        return bucket;
      }
    }
  }
  if (state.is(Blocks::POWDER_SNOW)) {
    world.setBlock(target, airState(), 3);
    return &Items::POWDER_SNOW_BUCKET;
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// Core Dispense Behaviors
// ---------------------------------------------------------------------------
template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack dispenseTntT(W &world, Pos pos, Direction facing,
                              const Item &item, ItemStack stack) {
  if (!dispenser_detail::tntExplodes<W, Traits>(world)) {
    dispenser_detail::emitDispenseEvents<W, Traits>(
        world, pos, facing, kLevelEventSoundDispenserFail);
    return stack;
  }
  const Pos target = pos.relative(facing);
  dispenser_detail::spawnDispensedTnt<W, Traits>(world, target);
  dispenser_detail::emitDispenseEvents<W, Traits>(
      world, pos, facing, kLevelEventSoundDispenserDispense);
  --stack.count;
  dispenser_detail::logDispense<W, Traits>(world, pos, "dispense_tnt",
                                           item.name());
  return stack.count > 0 ? stack : ItemStack{};
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack dispenseFluidBucketT(W &world, Pos pos, Direction facing,
                                      typename Traits::DispenserHandle &entity,
                                      const Item &item, ItemStack stack,
                                      const Fluid &fluid) {
  const Pos target = pos.relative(facing);
  if (tryPlaceFluidFromBucketT<W, Traits>(world, target, fluid)) {
    dispenser_detail::logDispense<W, Traits>(world, pos, "dispense_bucket",
                                             item.name());
    return consumeDispenseRemainderHandleT<W, Traits>(
        world, pos, facing, entity, std::move(stack), itemStack(Items::BUCKET, 1));
  }
  return defaultDispenseItemBehaviorT<W, Traits>(world, pos, facing,
                                               std::move(stack));
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack dispenseEmptyBucketT(W &world, Pos pos, Direction facing,
                                      typename Traits::DispenserHandle &entity,
                                      const Item &, ItemStack stack) {
  const Pos target = pos.relative(facing);
  if (const Item *picked = tryPickupFluidWithBucketT<W, Traits>(world, target)) {
    dispenser_detail::onFluidPickedUp<W, Traits>(world, pos, target, *picked);
    return consumeDispenseRemainderHandleT<W, Traits>(
        world, pos, facing, entity, std::move(stack), itemStack(*picked, 1));
  }
  return defaultDispenseItemBehaviorT<W, Traits>(world, pos, facing,
                                               std::move(stack));
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool canLightFlameTargetT(const W &world, const BlockState &state) {
  if (!(dispenser_detail::hasTag<W, Traits>(world, state, BlockTag::Campfires) ||
        dispenser_detail::hasTag<W, Traits>(world, state, BlockTag::Candles) ||
        dispenser_detail::hasTag<W, Traits>(world, state,
                                            BlockTag::CandleCakes))) {
    return false;
  }
  if (state.block().isWaterloggedHost() && waterloggedOf(state))
    return false;
  return !litOf(state);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool canSurviveFireAtT(W &world, Pos p, bool soul) {
  if (soul) {
    return dispenser_detail::hasTag<W, Traits>(
        world, world.getBlock(p.relative(Direction::Down)),
        BlockTag::SoulFireBaseBlocks);
  }
  const Pos below = p.relative(Direction::Down);
  const BlockState belowState = world.getBlock(below);
  if (dispenser_detail::faceSturdy<W, Traits>(world, below, belowState,
                                              Direction::Up))
    return true;
  for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                      Direction::South, Direction::West, Direction::East}) {
    if (world.getBlock(p.relative(d)).block().metadata().ignitedByLava)
      return true;
  }
  return false;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack dispenseFlintAndSteelT(W &world, Pos pos,
                                        const BlockState &state,
                                        Direction facing, ItemStack stack) {
  const Pos target = pos.relative(facing);
  if (!world.isLoaded(target)) {
    dispenser_detail::emitDispenseEvents<W, Traits>(
        world, pos, facing, kLevelEventSoundDispenserFail);
    return stack;
  }
  const BlockState targetState = world.getBlock(target);
  bool success = false;
  if (targetState.isAir()) {
    const bool soul = canSurviveFireAtT<W, Traits>(world, target, true);
    if (soul || canSurviveFireAtT<W, Traits>(world, target, false) ||
        dispenser_detail::isPortalPlacementAt<W, Traits>(world, target, facing)) {
      const BlockState fireState =
          soul ? Blocks::SOUL_FIRE.defaultState()
               : tuff::fire_sim::fireGetStateForPlacementT(
                     world, target,
                     [](W &w, Pos p, const BlockState &s, Direction d) {
                       return dispenser_detail::faceSturdy<W, Traits>(w, p, s,
                                                                      d);
                     });
      world.setBlock(target, fireState, 3);
      dispenser_detail::onFlintAndSteelPlacedFire<W, Traits>(world, pos, state,
                                                             target, soul);
      dispenser_detail::hurtFlintAndSteel<W, Traits>(world, stack);
      success = true;
    }
  } else if (canLightFlameTargetT<W, Traits>(world, targetState)) {
    world.setBlock(target, targetState.with("lit", "true"), 3);
    dispenser_detail::onFlintAndSteelLitBlock<W, Traits>(world, pos, state,
                                                          target, targetState);
    dispenser_detail::hurtFlintAndSteel<W, Traits>(world, stack);
    success = true;
  } else if (targetState.is(Blocks::TNT)) {
    if (world.primeTntBlock(target)) {
      dispenser_detail::onFlintAndSteelIgnitedTnt<W, Traits>(world, pos);
      dispenser_detail::hurtFlintAndSteel<W, Traits>(world, stack);
      success = true;
    }
  }
  dispenser_detail::emitDispenseEvents<W, Traits>(
      world, pos, facing,
      success ? kLevelEventSoundDispenserDispense
              : kLevelEventSoundDispenserFail);
  return stack;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack dispenseShulkerBoxT(W &world, Pos pos, const BlockState &state,
                                     Direction facing, const Item &item,
                                     ItemStack stack) {
  const Block *blk = item.primaryBlock();
  const Pos target = pos.relative(facing);
  if (!blk || !world.isLoaded(target)) {
    dispenser_detail::emitDispenseEvents<W, Traits>(
        world, pos, facing, kLevelEventSoundDispenserFail);
    return stack;
  }
  const BlockState existing = world.getBlock(target);
  if ((!existing.isAir() &&
       !dispenser_detail::isBlockReplaceable<W, Traits>(world, existing)) ||
      dispenser_detail::isBlockPlacementObstructedByEntity<W, Traits>(world,
                                                                      target)) {
    dispenser_detail::emitDispenseEvents<W, Traits>(
        world, pos, facing, kLevelEventSoundDispenserFail);
    return stack;
  }
  const Direction clickedFace =
      world.getBlock(target.relative(Direction::Down)).isAir() ? facing
                                                               : Direction::Up;
  const BlockState placed =
      blk->defaultState().with("facing", directionName(clickedFace));
  if (!world.setBlock(target, placed, 11)) {
    dispenser_detail::emitDispenseEvents<W, Traits>(
        world, pos, facing, kLevelEventSoundDispenserFail);
    return stack;
  }
  dispenser_detail::onShulkerBoxDispensed<W, Traits>(world, pos, state, target,
                                                     placed, stack);
  dispenser_detail::emitDispenseEvents<W, Traits>(
      world, pos, facing, kLevelEventSoundDispenserDispense);
  --stack.count;
  dispenser_detail::logDispense<W, Traits>(world, pos, "dispense_shulker_box",
                                           item.name());
  return stack.count > 0 ? stack : ItemStack{};
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack dispenseMinecartT(W &world, Pos pos, Direction facing,
                                   const Item &item, ItemStack stack) {
  const Pos target = pos.relative(facing);
  const BlockState front = world.getBlock(target);
  double yOffset = 0.0;
  bool placeCart = false;
  if (isRailBlock(front)) {
    yOffset = railShapeIsSlope(railShapeOf(front)) ? 0.6 : 0.1;
    placeCart = true;
  } else if (front.isAir()) {
    const BlockState below = world.getBlock(target.relative(Direction::Down));
    if (isRailBlock(below)) {
      yOffset =
          (facing != Direction::Down && railShapeIsSlope(railShapeOf(below)))
              ? -0.4
              : -0.9;
      placeCart = true;
    }
  }
  if (!placeCart)
    return defaultDispenseItemBehaviorT<W, Traits>(world, pos, facing,
                                                 std::move(stack));
  const Pos step = Pos{}.relative(facing);
  const Vec3 cartPos{pos.x + 0.5 + step.x * 1.125,
                     std::floor(pos.y + 0.5) + step.y + yOffset,
                     pos.z + 0.5 + step.z * 1.125};
  if (!dispenser_detail::spawnDispensedMinecart<W, Traits>(world, cartPos, item,
                                                           stack)) {
    return defaultDispenseItemBehaviorT<W, Traits>(world, pos, facing,
                                                 std::move(stack));
  }
  dispenser_detail::emitDispenseEvents<W, Traits>(
      world, pos, facing, kLevelEventSoundDispenserDispense);
  --stack.count;
  dispenser_detail::logDispense<W, Traits>(world, pos, "dispense_minecart",
                                           item.name());
  return stack.count > 0 ? stack : ItemStack{};
}

// ---------------------------------------------------------------------------
// Block Callbacks & Tick Entry Points
// ---------------------------------------------------------------------------
inline BlockState dispenserPlacementStateT(const BlockState &base,
                                           Direction primaryLookDir) {
  return base.with("facing", directionName(opposite(primaryLookDir)));
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void dispenserOnPlaceT(W &world, Pos pos, const BlockState &state,
                              const BlockState &, bool) {
  Traits::ensureContainer(world, pos, state);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void dispenserAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                    bool) {
  Traits::updateNeighbourForOutputSignal(world, pos, state.block());
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void dispenserNeighborChangedT(W &world, Pos pos,
                                      const BlockState &state, const BlockRef &,
                                      bool) {
  const bool powered = world.hasNeighborSignal(pos) ||
#ifdef TUFF_CARPET
                       carpet::hasQuasiSignal(world, pos);
#else
                       world.hasNeighborSignal(pos.relative(Direction::Up));
#endif
  const bool triggered = state.getView("triggered", "false") == "true";
  if (powered && !triggered) {
    world.scheduleTick(pos, state.block(), 4);
    world.setBlock(pos, state.with("triggered", "true"), 2);
  } else if (!powered && triggered) {
    world.setBlock(pos, state.with("triggered", "false"), 2);
  }
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void executeDispenseItemT(W &world, Pos pos, const BlockState &state,
                                 typename Traits::DispenserHandle &entity,
                                 int slot) {
  const Direction facing =
      directionFromString(state.getView("facing", "north"));
  ItemStack stack = Traits::dispenserGetItem(entity, slot);
  if (stack.empty())
    return;
  const Item *item = stack.item();
  if (!item) {
    ItemStack split = stack;
    split.count = 1;
    --stack.count;
    Traits::dispenserSetItem(entity, slot, stack);
    Traits::setDispenserChanged(world, entity);
    spawnDefaultDispensedItemT<W, Traits>(world, pos, facing, std::move(split));
    dispenser_detail::emitDispenseEvents<W, Traits>(
        world, pos, facing, kLevelEventSoundDispenserDispense);
    return;
  }

  ItemStack updated;
  if (auto custom = dispenser_detail::tryHostCustomDispense<W, Traits>(
          world, pos, state, facing, entity, slot, *item, stack)) {
    updated = std::move(*custom);
  } else if (item == &Items::TNT) {
    updated = dispenseTntT<W, Traits>(world, pos, facing, *item, stack);
  } else if (item == &Items::FLINT_AND_STEEL) {
    updated =
        dispenseFlintAndSteelT<W, Traits>(world, pos, state, facing, stack);
  } else if (item == &Items::WATER_BUCKET) {
    updated = dispenseFluidBucketT<W, Traits>(world, pos, facing, entity, *item,
                                              stack, Fluids::water());
  } else if (item == &Items::LAVA_BUCKET) {
    updated = dispenseFluidBucketT<W, Traits>(world, pos, facing, entity, *item,
                                              stack, Fluids::lava());
  } else if (item == &Items::BUCKET) {
    updated =
        dispenseEmptyBucketT<W, Traits>(world, pos, facing, entity, *item, stack);
  } else if (const Block *pb = item->primaryBlock();
             pb && pb->isShulkerBox()) {
    updated = dispenseShulkerBoxT<W, Traits>(world, pos, state, facing, *item,
                                           stack);
  } else if (item->behavior() == ItemBehaviorKind::Minecart) {
    updated =
        dispenseMinecartT<W, Traits>(world, pos, facing, *item, stack);
  } else {
    updated = defaultDispenseItemBehaviorT<W, Traits>(world, pos, facing, stack);
  }

  if (!Traits::isContainerStillAt(world, pos, entity))
    return;
  if (!(updated == stack)) {
    Traits::dispenserSetItem(entity, slot, updated);
    Traits::setDispenserChanged(world, entity);
  }
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void dispenserTickT(W &world, Pos pos, const BlockState &state) {
  auto entity = Traits::dispenserAt(world, pos);
  if (!entity)
    return;
  const int slot = dispenserGetRandomSlotHandleT<W, Traits>(world, *entity);
  if (!Traits::isContainerStillAt(world, pos, *entity))
    return;
  if (slot < 0) {
    dispenser_detail::onDispenserFail<W, Traits>(world, pos, state);
    return;
  }
  executeDispenseItemT<W, Traits>(world, pos, state, *entity, slot);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void dropperTickT(W &world, Pos pos, const BlockState &state) {
  auto entity = Traits::dispenserAt(world, pos);
  if (!entity)
    return;
  const int slot = dispenserGetRandomSlotHandleT<W, Traits>(world, *entity);
  if (!Traits::isContainerStillAt(world, pos, *entity))
    return;
  if (slot < 0) {
    dispenser_detail::onDropperFail<W, Traits>(world, pos);
    return;
  }
  const ItemStack src = Traits::dispenserGetItem(*entity, slot);
  if (src.empty())
    return;
  const Direction facing =
      directionFromString(state.getView("facing", "north"));
  const Pos targetPos = pos.relative(facing);
  const BlockState targetState = world.getBlock(targetPos);
  if (targetState.is(Blocks::COMPOSTER)) {
    if (opposite(facing) == Direction::Up &&
        composterTryInsertItemT<W, Traits>(world, targetPos, targetState,
                                           src)) {
      if (!Traits::isContainerStillAt(world, pos, *entity))
        return;
      ItemStack copy = src;
      --copy.count;
      Traits::dispenserSetItem(*entity, slot, copy);
      Traits::setDispenserChanged(world, *entity);
      dispenser_detail::logDispense<W, Traits>(world, pos, "drop_insert",
                                               src.id());
    }
    return;
  }
  typename Traits::ResolvedView into = Traits::resolveView(world, targetPos);
  if (Traits::viewValid(into)) {
    Traits::viewUnpackLoot(world, into, /*skipCrafter=*/true);
    ItemStack single = src;
    single.count = 1;
    ItemStack remainder = addItemToResolvedT<W, Traits>(
        world, nullptr, into, single, opposite(facing));
    if (!Traits::isContainerStillAt(world, pos, *entity))
      return;
    if (remainder.empty()) {
      ItemStack copy = src;
      --copy.count;
      Traits::dispenserSetItem(*entity, slot, copy);
      Traits::setDispenserChanged(world, *entity);
      dispenser_detail::logDispense<W, Traits>(world, pos, "drop_insert",
                                               single.id());
    }
    return;
  }
  {
    ItemStack single = src;
    single.count = 1;
    if (auto extra = dispenser_detail::tryDropperInsertExtra<W, Traits>(
            world, targetPos, facing, single)) {
      if (!Traits::isContainerStillAt(world, pos, *entity))
        return;
      if (*extra) {
        ItemStack copy = src;
        --copy.count;
        Traits::dispenserSetItem(*entity, slot, copy);
        Traits::setDispenserChanged(world, *entity);
        dispenser_detail::logDispense<W, Traits>(world, pos, "drop_insert",
                                                 single.id());
      }
      return;
    }
  }
  // No container ahead: default drop into world.
  ItemStack copy = src;
  ItemStack single = copy;
  single.count = 1;
  --copy.count;
  Traits::dispenserSetItem(*entity, slot, copy);
  Traits::setDispenserChanged(world, *entity);
  spawnDefaultDispensedItemT<W, Traits>(world, pos, facing, std::move(single));
  dispenser_detail::emitDispenseEvents<W, Traits>(
      world, pos, facing, kLevelEventSoundDispenserDispense);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void registerDispenserDropperPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  {
    auto beh = table.callbacksForRegistration(Blocks::DISPENSER, mode);
    beh.onPlace = &dispenserOnPlaceT<W, Traits>;
    beh.affectNeighborsAfterRemoval = &dispenserAffectRemovalT<W, Traits>;
    beh.neighborChanged = &dispenserNeighborChangedT<W, Traits>;
    beh.tick = &dispenserTickT<W, Traits>;
    beh.getAnalogOutputSignal = &detail::containerAnalogAdapter<W, Traits>;
    table.registerBlock(Blocks::DISPENSER, beh, mode);
  }
  {
    auto beh = table.callbacksForRegistration(Blocks::DROPPER, mode);
    beh.onPlace = &dispenserOnPlaceT<W, Traits>;
    beh.affectNeighborsAfterRemoval = &dispenserAffectRemovalT<W, Traits>;
    beh.neighborChanged = &dispenserNeighborChangedT<W, Traits>;
    beh.tick = &dropperTickT<W, Traits>;
    beh.getAnalogOutputSignal = &detail::containerAnalogAdapter<W, Traits>;
    table.registerBlock(Blocks::DROPPER, beh, mode);
  }
}

} // namespace tuff::sim
