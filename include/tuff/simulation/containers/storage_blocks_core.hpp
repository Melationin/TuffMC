#pragma once
// Templated 26.1 container storage block kernels (zero World / Entity /
// BlockEntity / tuff_core dependencies):
// Double-chest resolution, comparator analog signals, Chest / TrappedChest /
// CopperChest / Barrel / ShulkerBox / Composter behaviours, and scattered
// container content dropping.
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/copper_family.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace tuff::sim {

template <typename W> struct ContainerWorldTraitsDefault {
  static bool hasCatSittingOnChest(const W &, Pos) noexcept { return false; }

  static bool isCopperChest(const W &world, const BlockState &state) noexcept {
    if constexpr (requires { world.hasTag(state, BlockTag::CopperChests); }) {
      return world.hasTag(state, BlockTag::CopperChests);
    } else {
      return isCopperChestBlockState(state);
    }
  }

  static bool canChestsConnect(const W &world, const BlockState &a,
                               const BlockState &b) noexcept {
    if (!isChestBlockState(a) || !isChestBlockState(b))
      return false;
    if (a.sameBlock(b))
      return true;
    return isCopperChest(world, a) && isCopperChest(world, b);
  }

  static bool hasContainer(const W &world, Pos pos) noexcept {
    if constexpr (requires { world.containerAt(pos); }) {
      return world.containerAt(pos) != nullptr;
    } else {
      return false;
    }
  }

  template <typename Handle>
  static bool isContainerStillAt(const W &world, Pos pos,
                                 const Handle &h) noexcept {
    if constexpr (requires { world.containerAt(pos); }) {
      if constexpr (requires { h.removed; }) {
        return !h.removed && world.containerAt(pos) == &h;
      } else {
        return world.containerAt(pos) == &h;
      }
    } else {
      return true;
    }
  }

  static std::span<const ItemStack> containerItems(const W &world,
                                                   Pos pos) noexcept {
    if constexpr (requires { world.containerAt(pos)->inv.items; }) {
      if (const auto *c = world.containerAt(pos))
        return c->inv.items;
    }
    return {};
  }

  static int singleComparatorSignal(const W &world, Pos pos) noexcept {
    if constexpr (requires {
                    world.containerAt(pos)->inv.singleComparatorSignal();
                  }) {
      if (const auto *c = world.containerAt(pos))
        return c->inv.singleComparatorSignal();
    }
    return 0;
  }

  static void unpackContainerLoot(W &, Pos) noexcept {}

  static bool isTrappedChestContainer(const W &world, Pos pos) noexcept {
    if constexpr (requires { world.containerAt(pos)->inv.kind; }) {
      const auto *c = world.containerAt(pos);
      return c != nullptr && c->inv.kind == ContainerKind::TrappedChest;
    } else {
      return false;
    }
  }

  static int containerOpenCount(const W &world, Pos pos) noexcept {
    if constexpr (requires { world.containerAt(pos)->openCount; }) {
      if (const auto *c = world.containerAt(pos))
        return c->openCount;
    }
    return 0;
  }

  static void ensureContainer(W &world, Pos pos, const BlockState &state) {
    if constexpr (requires {
                    world.ensureContainer(
                        pos, containerKindFromBlockState(state));
                  }) {
      const ContainerKind kind = containerKindFromBlockState(state);
      if (kind != ContainerKind::Unknown)
        world.ensureContainer(pos, kind);
    }
  }

  static void recheckContainerOpen(W &, Pos, const BlockState &) noexcept {}

  static void updateNeighbourForOutputSignal(W &world, Pos pos,
                                             const Block &block) {
    if constexpr (requires {
                    world.updateNeighbourForOutputSignal(pos, block);
                  }) {
      world.updateNeighbourForOutputSignal(pos, block);
    }
  }

  static void scheduleWaterTick(W &world, Pos pos) {
    if constexpr (requires {
                    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                                            Fluids::water().tickDelay());
                  }) {
      world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                          Fluids::water().tickDelay());
    }
  }

  static bool isShulkerBoxNotClosed(const W &, Pos) noexcept { return false; }

  static bool noCollision(W &world, const Aabb &box) {
    if constexpr (requires { world.noCollision(box); }) {
      return world.noCollision(box);
    } else {
      return true;
    }
  }

  static void spawnItemEntity(W &world, Vec3 pos, ItemStack stack,
                              Vec3 motion) {
    if constexpr (requires {
                    world.spawnItemEntity(pos, std::move(stack), motion);
                  }) {
      world.spawnItemEntity(pos, std::move(stack), motion);
    }
  }

  static void dropItemStackScattered(W &world, Pos pos, ItemStack stack);

  static void gameEventBlockChange(W &, Pos, const BlockState &) noexcept {}

  static void levelEventComposterFill(W &, Pos, int) noexcept {}
};

template <typename W>
struct ContainerWorldTraits : ContainerWorldTraitsDefault<W> {};

namespace detail {

constexpr Direction chestHorizontalClockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::East;
  case Direction::East:
    return Direction::South;
  case Direction::South:
    return Direction::West;
  case Direction::West:
    return Direction::North;
  default:
    return d;
  }
}

constexpr Direction chestHorizontalCounterClockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::West;
  case Direction::West:
    return Direction::South;
  case Direction::South:
    return Direction::East;
  case Direction::East:
    return Direction::North;
  default:
    return d;
  }
}

template <typename Rng>
inline double storageRandomTriangle(Rng &rng, double origin,
                                    double deviation) {
  return origin + deviation * (rng.nextDouble() - rng.nextDouble());
}

} // namespace detail

// ---------------------------------------------------------------------------
// Scattered Content Dropping
// ---------------------------------------------------------------------------
template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void dropItemStackScatteredT(W &world, Pos pos, ItemStack stack) {
  if (stack.empty())
    return;
  constexpr double kWidth = 0.25;
  constexpr double kRange = 1.0 - kWidth;
  constexpr double kHalf = kWidth / 2.0;
  const double xo = pos.x + world.random.nextDouble() * kRange + kHalf;
  const double yo = pos.y + world.random.nextDouble() * kRange;
  const double zo = pos.z + world.random.nextDouble() * kRange + kHalf;
  while (!stack.empty()) {
    const int splitCount =
        std::min(stack.count, world.random.nextInt(21) + 10);
    ItemStack piece = stack;
    piece.count = splitCount;
    stack.count -= splitCount;
    const Vec3 motion{
        detail::storageRandomTriangle(world.random, 0.0, 0.11485000171139836),
        detail::storageRandomTriangle(world.random, 0.2, 0.11485000171139836),
        detail::storageRandomTriangle(world.random, 0.0, 0.11485000171139836),
    };
    Traits::spawnItemEntity(world, Vec3{xo, yo, zo}, std::move(piece), motion);
  }
}

template <typename W>
inline void
ContainerWorldTraitsDefault<W>::dropItemStackScattered(W &world, Pos pos,
                                                     ItemStack stack) {
  dropItemStackScatteredT<W, ContainerWorldTraits<W>>(world, pos,
                                                      std::move(stack));
}

template <typename W, typename Traits = ContainerWorldTraits<W>,
          typename ContainerSlots>
inline void dropContainerContentsT(W &world, Pos pos, ContainerSlots &slots) {
  if constexpr (requires {
                  slots.size();
                  slots.removeItemNoUpdate(0);
                }) {
    for (int i = 0; i < slots.size(); ++i) {
      ItemStack stack = slots.removeItemNoUpdate(i);
      if (!stack.empty())
        Traits::dropItemStackScattered(world, pos, std::move(stack));
    }
  } else if constexpr (requires {
                         slots.containerSize();
                         slots.removeItemNoUpdate(0);
                       }) {
    for (int i = 0; i < slots.containerSize(); ++i) {
      ItemStack stack = slots.removeItemNoUpdate(i);
      if (!stack.empty())
        Traits::dropItemStackScattered(world, pos, std::move(stack));
    }
  } else {
    for (ItemStack &slot : slots) {
      if (!slot.empty()) {
        ItemStack stack = std::move(slot);
        slot = {};
        Traits::dropItemStackScattered(world, pos, std::move(stack));
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Double-Chest & Container View Resolution + Comparator Signal
// ---------------------------------------------------------------------------
template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool isChestBlockedT(const W &world, Pos pos) {
  if (isRedstoneConductor(world.getBlock(pos.relative(Direction::Up))))
    return true;
  return Traits::hasCatSittingOnChest(world, pos);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline std::optional<Pos>
resolveDoubleChestPartnerT(const W &world, Pos pos, const BlockState &state) {
  if (!isChestBlockState(state))
    return std::nullopt;
  const std::string_view type = state.getView("type", "single");
  if (type != "left" && type != "right")
    return std::nullopt;
  const Pos partnerPos = chestConnectedPos(pos, state);
  const BlockState partnerState = world.getBlock(partnerPos);
  const std::string_view partnerType = partnerState.getView("type", "single");
  const std::string_view expectedPartnerType =
      (type == "left") ? std::string_view{"right"} : std::string_view{"left"};
  if (Traits::canChestsConnect(world, state, partnerState) &&
      partnerType == expectedPartnerType &&
      partnerState.getView("facing") == state.getView("facing")) {
    return partnerPos;
  }
  return std::nullopt;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline int containerComparatorSignalT(W &world, Pos pos,
                                      const BlockState &state) {
  if (!world.isLoaded(pos) || !Traits::hasContainer(world, pos))
    return 0;

  if (isChestBlockState(state)) {
    if (isChestBlockedT<W, Traits>(world, pos))
      return 0;
    if (const auto partnerPos =
            resolveDoubleChestPartnerT<W, Traits>(world, pos, state)) {
      if (isChestBlockedT<W, Traits>(world, *partnerPos))
        return 0;
      if (Traits::hasContainer(world, *partnerPos)) {
        Traits::unpackContainerLoot(world, pos);
        Traits::unpackContainerLoot(world, *partnerPos);
        // ChestBlock.getBlockType: RIGHT is FIRST (0..26), LEFT is SECOND.
        const bool selfIsRight = (state.getView("type", "single") == "right");
        const Pos firstPos = selfIsRight ? pos : *partnerPos;
        const Pos secondPos = selfIsRight ? *partnerPos : pos;
        return computeCompoundComparatorSignal(
            Traits::containerItems(world, firstPos),
            Traits::containerItems(world, secondPos));
      }
    }
  }

  Traits::unpackContainerLoot(world, pos);
  return Traits::singleComparatorSignal(world, pos);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline int trappedChestSignalT(const W &world, Pos pos) {
  if (!Traits::isTrappedChestContainer(world, pos))
    return 0;
  return std::clamp(Traits::containerOpenCount(world, pos), 0, 15);
}

// ---------------------------------------------------------------------------
// Chest & Trapped Chest
// ---------------------------------------------------------------------------
template <typename W, typename Traits = ContainerWorldTraits<W>>
inline BlockState chestPlacementStateT(const W &world, Pos pos,
                                       const BlockState &base,
                                       Direction playerHorizontal,
                                       Direction clickedFace, bool sneaking) {
  auto candidatePartnerFacing =
      [&](Direction dir) -> std::optional<Direction> {
    const BlockState neighbour = world.getBlock(pos.relative(dir));
    if (Traits::canChestsConnect(world, base, neighbour) &&
        neighbour.getView("type", "single") == "single") {
      return directionFromString(neighbour.getView("facing", "north"));
    }
    return std::nullopt;
  };

  std::string_view type = "single";
  Direction facing = opposite(playerHorizontal);
  const bool horizontalFace = clickedFace == Direction::North ||
                              clickedFace == Direction::South ||
                              clickedFace == Direction::West ||
                              clickedFace == Direction::East;
  if (horizontalFace && sneaking) {
    auto nf = candidatePartnerFacing(opposite(clickedFace));
    if (nf &&
        (*nf == Direction::North || *nf == Direction::South) !=
            (clickedFace == Direction::North ||
             clickedFace == Direction::South)) {
      facing = *nf;
      type = (detail::chestHorizontalCounterClockWise(facing) ==
              opposite(clickedFace))
                 ? "right"
                 : "left";
    }
  }
  if (type == "single" && !sneaking) {
    if (candidatePartnerFacing(detail::chestHorizontalClockWise(facing)) ==
        facing) {
      type = "left";
    } else if (candidatePartnerFacing(
                   detail::chestHorizontalCounterClockWise(facing)) == facing) {
      type = "right";
    }
  }
  BlockState placed =
      base.with("facing", directionName(facing)).with("type", type);
  if (type != "single" && Traits::isCopperChest(world, placed)) {
    const BlockState connectedState =
        world.getBlock(chestConnectedPos(pos, placed));
    if (Traits::isCopperChest(world, connectedState)) {
      const Block *placedBlock = &placed.block();
      const Block *connectedBlock = &connectedState.block();
      const auto stageA = copperWeatherStage(*placedBlock);
      const auto stageB = copperWeatherStage(*connectedBlock);
      if (stageA && stageB) {
        if (isWaxedCopper(*placedBlock) != isWaxedCopper(*connectedBlock)) {
          if (const Block *unwaxed = copperUnwaxed(*placedBlock))
            placedBlock = unwaxed;
          if (const Block *unwaxed = copperUnwaxed(*connectedBlock))
            connectedBlock = unwaxed;
        }
        const Block *leastOxidized =
            static_cast<int>(*stageA) <= static_cast<int>(*stageB)
                ? placedBlock
                : connectedBlock;
        BlockState resolved = leastOxidized->defaultState();
        for (const auto &prop :
             placed.block().stateDefinition().properties()) {
          if (resolved.hasProperty(prop.name()))
            resolved = resolved.with(prop.name(), placed.getView(prop.name()));
        }
        return resolved;
      }
    }
  }
  return placed;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline BlockState chestUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                    Direction direction, Pos,
                                    const BlockState &neighbor) {
  if (waterloggedOf(state))
    Traits::scheduleWaterTick(world, pos);
  BlockState updated = state;
  const bool isHorizontal =
      direction == Direction::North || direction == Direction::South ||
      direction == Direction::West || direction == Direction::East;
  if (Traits::canChestsConnect(world, state, neighbor) && isHorizontal) {
    const std::string_view neighbourType = neighbor.getView("type", "single");
    if (state.getView("type", "single") == "single" &&
        neighbourType != "single" &&
        state.getView("facing") == neighbor.getView("facing") &&
        chestConnectedDir(neighbor) == opposite(direction)) {
      updated = state.with("type", neighbourType == "left" ? "right" : "left");
    }
  } else if (state.getView("type", "single") != "single" &&
             chestConnectedDir(state) == direction) {
    updated = state.with("type", "single");
  }
  if (Traits::isCopperChest(world, state) &&
      Traits::isCopperChest(world, neighbor)) {
    if (updated.getView("type", "single") != "single" &&
        chestConnectedDir(updated) == direction) {
      BlockState synced = neighbor.block().defaultState();
      for (const auto &prop : updated.block().stateDefinition().properties()) {
        if (synced.hasProperty(prop.name()))
          synced = synced.with(prop.name(), updated.getView(prop.name()));
      }
      return synced;
    }
  }
  return updated;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void chestOnPlaceT(W &world, Pos pos, const BlockState &state,
                          const BlockState &, bool) {
  Traits::ensureContainer(world, pos, state);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void chestAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                bool) {
  Traits::updateNeighbourForOutputSignal(world, pos, state.block());
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void chestTickT(W &world, Pos pos, const BlockState &state) {
  Traits::recheckContainerOpen(world, pos, state);
}

// ---------------------------------------------------------------------------
// Barrel
// ---------------------------------------------------------------------------
inline BlockState barrelPlacementStateT(const BlockState &base,
                                        Direction primaryLookDir) {
  return base.with("facing", directionName(opposite(primaryLookDir)));
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void barrelOnPlaceT(W &world, Pos pos, const BlockState &state,
                           const BlockState &, bool) {
  Traits::ensureContainer(world, pos, state);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void barrelAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                 bool) {
  Traits::updateNeighbourForOutputSignal(world, pos, state.block());
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void barrelTickT(W &world, Pos pos, const BlockState &state) {
  if (state.is(Blocks::BARREL))
    Traits::recheckContainerOpen(world, pos, state);
}

// ---------------------------------------------------------------------------
// Shulker Box
// ---------------------------------------------------------------------------
inline Aabb shulkerProgressDeltaAabb(float size, Direction direction,
                                     float progressFrom, float progressTo,
                                     Vec3 position) noexcept {
  const double s = static_cast<double>(size);
  Aabb aabb{-s * 0.5, 0.0, -s * 0.5, s * 0.5, s, s * 0.5};
  const Pos step = Pos{}.relative(direction);
  const double maxMovement =
      static_cast<double>(std::max(progressFrom, progressTo));
  const double minMovement =
      static_cast<double>(std::min(progressFrom, progressTo));
  const double ex = step.x * maxMovement * s;
  const double ey = step.y * maxMovement * s;
  const double ez = step.z * maxMovement * s;
  if (ex < 0.0)
    aabb.minX += ex;
  else if (ex > 0.0)
    aabb.maxX += ex;
  if (ey < 0.0)
    aabb.minY += ey;
  else if (ey > 0.0)
    aabb.maxY += ey;
  if (ez < 0.0)
    aabb.minZ += ez;
  else if (ez > 0.0)
    aabb.maxZ += ez;
  const double cx = -step.x * (1.0 + minMovement) * s;
  const double cy = -step.y * (1.0 + minMovement) * s;
  const double cz = -step.z * (1.0 + minMovement) * s;
  if (cx < 0.0)
    aabb.minX -= cx;
  else if (cx > 0.0)
    aabb.maxX -= cx;
  if (cy < 0.0)
    aabb.minY -= cy;
  else if (cy > 0.0)
    aabb.maxY -= cy;
  if (cz < 0.0)
    aabb.minZ -= cz;
  else if (cz > 0.0)
    aabb.maxZ -= cz;
  aabb.minX += position.x;
  aabb.maxX += position.x;
  aabb.minY += position.y;
  aabb.maxY += position.y;
  aabb.minZ += position.z;
  aabb.maxZ += position.z;
  return aabb;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool shulkerBoxCanOpenT(W &world, Pos pos, const BlockState &state) {
  if (Traits::isShulkerBoxNotClosed(world, pos))
    return true;
  const Direction facing = directionFromString(state.getView("facing", "up"));
  Aabb box = shulkerProgressDeltaAabb(
      1.0f, facing, 0.0f, 0.5f,
      Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5});
  constexpr double eps = 1.0e-6;
  box.minX += eps;
  box.minY += eps;
  box.minZ += eps;
  box.maxX -= eps;
  box.maxY -= eps;
  box.maxZ -= eps;
  return Traits::noCollision(world, box);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void shulkerBoxOnPlaceT(W &world, Pos pos, const BlockState &state,
                               const BlockState &, bool) {
  Traits::ensureContainer(world, pos, state);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void shulkerBoxAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                     bool) {
  Traits::updateNeighbourForOutputSignal(world, pos, state.block());
}

// ---------------------------------------------------------------------------
// Brewing Stand
// ---------------------------------------------------------------------------
template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void brewingStandOnPlaceT(W &world, Pos pos, const BlockState &state,
                                 const BlockState &, bool) {
  Traits::ensureContainer(world, pos, state);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void brewingStandAffectRemovalT(W &world, Pos pos,
                                         const BlockState &state, bool) {
  Traits::updateNeighbourForOutputSignal(world, pos, state.block());
}

// ---------------------------------------------------------------------------
// Composter
// ---------------------------------------------------------------------------
inline int composterAnalogSignal(const BlockState &state) noexcept {
  return static_cast<int>(propertyValue(state, PropertyKind::Level, 0));
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void composterOnPlaceT(W &world, Pos pos, const BlockState &state,
                              const BlockState &, bool) {
  if (composterAnalogSignal(state) == 7)
    world.scheduleTick(pos, state.block(), 20);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void composterTickT(W &world, Pos pos, const BlockState &state) {
  if (composterAnalogSignal(state) == 7) {
    world.setBlock(pos, state.with("level", "8"), 3);
    Traits::updateNeighbourForOutputSignal(world, pos, state.block());
  }
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool composterTryInsertItemT(W &world, Pos pos, const BlockState &state,
                                    const ItemStack &stack) {
  if (!state.is(Blocks::COMPOSTER) || stack.empty() ||
      !isCompostableItemId(stack.id())) {
    return false;
  }
  const int level = composterAnalogSignal(state);
  if (level >= 7)
    return false;
  const float chance = composterChanceForItem(stack.id());
  bool increased = false;
  if ((level == 0 && chance > 0.0f) || world.random.nextDouble() < chance) {
    const int nextLevel = level + 1;
    const BlockState nextState = state.with(
        PropertyKind::Level, static_cast<std::uint8_t>(nextLevel));
    world.setBlock(pos, nextState, 3);
    Traits::gameEventBlockChange(world, pos, nextState);
    if (nextLevel == 7)
      world.scheduleTick(pos, state.block(), 20);
    increased = true;
  }
  Traits::levelEventComposterFill(world, pos, increased ? 1 : 0);
  return true;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack composterTryExtractBoneMealT(W &world, Pos pos,
                                              const BlockState &state) {
  if (!state.is(Blocks::COMPOSTER) || composterAnalogSignal(state) != 8)
    return {};
  const BlockState nextState =
      state.with(PropertyKind::Level, std::uint8_t{0});
  world.setBlock(pos, nextState, 3);
  Traits::gameEventBlockChange(world, pos, nextState);
  return ItemStack(Items::BONE_MEAL, 1);
}

// ---------------------------------------------------------------------------
// Pack Registration
// ---------------------------------------------------------------------------
namespace detail {

template <typename W>
inline BlockSimulationBehaviours<W>
storageExistingOrEmpty(const BlockBehaviourTable<W> &table, const Block &block,
                       BehaviourRegistrationMode mode) {
  if (mode == BehaviourRegistrationMode::AllowOverride &&
      table.supportOf(block) == BehaviourSupport::Implemented) {
    return table.entryFor(block);
  }
  return BlockSimulationBehaviours<W>{};
}

template <typename W, typename Traits>
inline int containerAnalogAdapter(W &world, Pos pos, const BlockState &state,
                                  Direction) {
  return containerComparatorSignalT<W, Traits>(world, pos, state);
}

template <typename W, typename Traits>
inline bool alwaysSignalSourceAdapter(const W &, const BlockState &) {
  return true;
}

template <typename W, typename Traits>
inline int trappedChestGetSignalAdapter(const W &world, Pos pos,
                                        const BlockState &, Direction) {
  return trappedChestSignalT<W, Traits>(world, pos);
}

template <typename W, typename Traits>
inline int trappedChestGetDirectSignalAdapter(const W &world, Pos pos,
                                              const BlockState &,
                                              Direction dir) {
  return dir == Direction::Up ? trappedChestSignalT<W, Traits>(world, pos) : 0;
}

template <typename W>
inline int composterAnalogAdapter(W &, Pos, const BlockState &state,
                                  Direction) {
  return composterAnalogSignal(state);
}

} // namespace detail

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void registerStorageBlocksPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  {
    auto beh = detail::storageExistingOrEmpty(table, Blocks::BARREL, mode);
    beh.onPlace = &barrelOnPlaceT<W, Traits>;
    beh.affectNeighborsAfterRemoval = &barrelAffectRemovalT<W, Traits>;
    beh.tick = &barrelTickT<W, Traits>;
    beh.getAnalogOutputSignal = &detail::containerAnalogAdapter<W, Traits>;
    table.registerBlock(Blocks::BARREL, beh, mode);
  }

  {
    auto beh = detail::storageExistingOrEmpty(table, Blocks::COMPOSTER, mode);
    beh.onPlace = &composterOnPlaceT<W, Traits>;
    beh.tick = &composterTickT<W, Traits>;
    beh.getAnalogOutputSignal = &detail::composterAnalogAdapter<W>;
    table.registerBlock(Blocks::COMPOSTER, beh, mode);
  }

  {
    auto beh = detail::storageExistingOrEmpty(table, Blocks::BREWING_STAND, mode);
    beh.onPlace = &brewingStandOnPlaceT<W, Traits>;
    beh.affectNeighborsAfterRemoval = &brewingStandAffectRemovalT<W, Traits>;
    beh.getAnalogOutputSignal = &detail::containerAnalogAdapter<W, Traits>;
    table.registerBlock(Blocks::BREWING_STAND, beh, mode);
  }

  forEachRegisteredBlock([&](const Block &block) {
    if (&block == &Blocks::ENDER_CHEST)
      return;
    if (&block == &Blocks::TRAPPED_CHEST) {
      auto beh = detail::storageExistingOrEmpty(table, block, mode);
      beh.onPlace = &chestOnPlaceT<W, Traits>;
      beh.affectNeighborsAfterRemoval = &chestAffectRemovalT<W, Traits>;
      beh.updateShape = &chestUpdateShapeT<W, Traits>;
      beh.tick = &chestTickT<W, Traits>;
      beh.isSignalSource = &detail::alwaysSignalSourceAdapter<W, Traits>;
      beh.getSignal = &detail::trappedChestGetSignalAdapter<W, Traits>;
      beh.getDirectSignal =
          &detail::trappedChestGetDirectSignalAdapter<W, Traits>;
      beh.getAnalogOutputSignal = &detail::containerAnalogAdapter<W, Traits>;
      table.registerBlock(block, beh, mode);
    } else if (block.isChest() ||
               isCopperChestBlockState(block.defaultState())) {
      auto beh = detail::storageExistingOrEmpty(table, block, mode);
      beh.onPlace = &chestOnPlaceT<W, Traits>;
      beh.affectNeighborsAfterRemoval = &chestAffectRemovalT<W, Traits>;
      beh.updateShape = &chestUpdateShapeT<W, Traits>;
      beh.tick = &chestTickT<W, Traits>;
      beh.getAnalogOutputSignal = &detail::containerAnalogAdapter<W, Traits>;
      table.registerBlock(block, beh, mode);
    } else if (block.isShulkerBox()) {
      auto beh = detail::storageExistingOrEmpty(table, block, mode);
      beh.onPlace = &shulkerBoxOnPlaceT<W, Traits>;
      beh.affectNeighborsAfterRemoval = &shulkerBoxAffectRemovalT<W, Traits>;
      beh.getAnalogOutputSignal = &detail::containerAnalogAdapter<W, Traits>;
      table.registerBlock(block, beh, mode);
    }
  });
}

} // namespace tuff::sim
