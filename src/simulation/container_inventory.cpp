#include "tuff/simulation/containers/container_inventory.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace tuff::sim {
namespace {

constexpr Direction horizontalClockWise(Direction d) noexcept {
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

constexpr Direction horizontalCounterClockWise(Direction d) noexcept {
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

constexpr std::array<std::string_view, 3> kBrewingContainers = {
    "minecraft:potion",
    "minecraft:splash_potion",
    "minecraft:lingering_potion",
};

constexpr std::array<std::string_view, 21> kBrewingIngredients = {
    "minecraft:gunpowder",
    "minecraft:dragon_breath",
    "minecraft:glowstone_dust",
    "minecraft:redstone",
    "minecraft:nether_wart",
    "minecraft:breeze_rod",
    "minecraft:slime_block",
    "minecraft:stone",
    "minecraft:cobweb",
    "minecraft:golden_carrot",
    "minecraft:fermented_spider_eye",
    "minecraft:magma_cream",
    "minecraft:rabbit_foot",
    "minecraft:turtle_helmet",
    "minecraft:sugar",
    "minecraft:pufferfish",
    "minecraft:glistering_melon_slice",
    "minecraft:spider_eye",
    "minecraft:ghast_tear",
    "minecraft:blaze_powder",
    "minecraft:phantom_membrane",
};

bool isBrewingContainerItem(const ItemStack &stack) noexcept {
  if (stack.empty())
    return false;
  const std::string_view id = stack.id();
  for (std::string_view candidate : kBrewingContainers) {
    if (id == candidate)
      return true;
  }
  return false;
}

bool isBrewingIngredientItem(const ItemStack &stack) noexcept {
  if (stack.empty())
    return false;
  const std::string_view id = stack.id();
  for (std::string_view candidate : kBrewingIngredients) {
    if (id == candidate)
      return true;
  }
  return false;
}

bool isBrewingFuelItem(const ItemStack &stack) noexcept {
  return stack.is(Items::BLAZE_POWDER);
}

bool isFurnaceKind(ContainerKind kind) noexcept {
  return kind == ContainerKind::Furnace ||
         kind == ContainerKind::BlastFurnace || kind == ContainerKind::Smoker;
}

} // namespace

int defaultSlotCountForContainerKind(ContainerKind kind) noexcept {
  switch (kind) {
  case ContainerKind::Chest:
  case ContainerKind::TrappedChest:
  case ContainerKind::Barrel:
  case ContainerKind::ShulkerBox:
    return 27;
  case ContainerKind::Hopper:
    return 5;
  case ContainerKind::Dispenser:
  case ContainerKind::Dropper:
  case ContainerKind::Crafter:
    return 9;
  case ContainerKind::Furnace:
  case ContainerKind::BlastFurnace:
  case ContainerKind::Smoker:
    return 3;
  case ContainerKind::BrewingStand:
    return 5;
  case ContainerKind::Unknown:
    return 0;
  }
  return 0;
}

ContainerKind containerKindFromBlockState(const BlockState &state) noexcept {
  if (state.is(Blocks::TRAPPED_CHEST))
    return ContainerKind::TrappedChest;
  if (isChestBlockState(state))
    return ContainerKind::Chest;
  if (state.is(Blocks::BARREL))
    return ContainerKind::Barrel;
  if (state.block().isShulkerBox())
    return ContainerKind::ShulkerBox;
  if (state.is(Blocks::HOPPER))
    return ContainerKind::Hopper;
  if (state.is(Blocks::DISPENSER))
    return ContainerKind::Dispenser;
  if (state.is(Blocks::DROPPER))
    return ContainerKind::Dropper;
  if (state.is(Blocks::CRAFTER))
    return ContainerKind::Crafter;
  if (state.is(Blocks::FURNACE))
    return ContainerKind::Furnace;
  if (state.is(Blocks::BLAST_FURNACE))
    return ContainerKind::BlastFurnace;
  if (state.is(Blocks::SMOKER))
    return ContainerKind::Smoker;
  if (state.is(Blocks::BREWING_STAND))
    return ContainerKind::BrewingStand;
  return ContainerKind::Unknown;
}

int containerEffectiveMaxStack(const ItemStack &stack,
                               int containerMax) noexcept {
  return std::min(containerMax, stack.maxStackSize());
}

bool canMergeContainerItems(const ItemStack &a, const ItemStack &b) noexcept {
  return !a.empty() && !b.empty() && a.isSameItemSameComponents(b) &&
         a.count < containerEffectiveMaxStack(a);
}

ContainerSummary computeContainerSummary(std::span<const ItemStack> items,
                                         int containerMax) noexcept {
  ContainerSummary out;
  int occupied = 0;
  int full = 0;
  float fillSum = 0.0f;
  for (const auto &s : items) {
    if (s.empty())
      continue;
    ++occupied;
    const int maxS =
        std::max(1, containerEffectiveMaxStack(s, containerMax));
    if (s.count >= maxS)
      ++full;
    fillSum += static_cast<float>(s.count) / static_cast<float>(maxS);
  }
  out.occupied = occupied;
  out.fullCount = full;
  out.empty = (occupied == 0);
  out.full = (full == static_cast<int>(items.size()));
  if (occupied == 0 || items.empty()) {
    out.comparatorSignal = 0;
  } else {
    const float avg = fillSum / static_cast<float>(items.size());
    out.comparatorSignal = static_cast<int>(std::floor(avg * 14.0f)) + 1;
  }
  return out;
}

int computeCompoundComparatorSignal(std::span<const ItemStack> first,
                                    std::span<const ItemStack> second,
                                    int containerMax) noexcept {
  const std::size_t totalSize = first.size() + second.size();
  if (totalSize == 0)
    return 0;
  float fillSum = 0.0f;
  int occupied = 0;
  for (const ItemStack &s : first) {
    if (!s.empty()) {
      ++occupied;
      const int maxS =
          std::max(1, containerEffectiveMaxStack(s, containerMax));
      fillSum += static_cast<float>(s.count) / static_cast<float>(maxS);
    }
  }
  for (const ItemStack &s : second) {
    if (!s.empty()) {
      ++occupied;
      const int maxS =
          std::max(1, containerEffectiveMaxStack(s, containerMax));
      fillSum += static_cast<float>(s.count) / static_cast<float>(maxS);
    }
  }
  if (occupied == 0)
    return 0;
  const float avg = fillSum / static_cast<float>(totalSize);
  return static_cast<int>(std::floor(avg * 14.0f)) + 1;
}

bool isShulkerBoxItem(const ItemStack &stack) noexcept {
  const Item *it = stack.item();
  const Block *blk = it ? it->primaryBlock() : nullptr;
  if (blk && blk->isShulkerBox())
    return true;
  const std::string_view id = stack.id();
  return id == "minecraft:shulker_box" || id.ends_with("_shulker_box");
}

bool containerCanPlaceItemBasic(ContainerKind kind, int slot,
                                const ItemStack &stack) noexcept {
  if (kind == ContainerKind::BrewingStand) {
    if (slot == 3)
      return isBrewingIngredientItem(stack);
    if (slot == 4)
      return isBrewingFuelItem(stack);
    if (slot >= 0 && slot <= 2)
      return isBrewingContainerItem(stack) || stack.is(Items::GLASS_BOTTLE);
    return false;
  }
  if (isFurnaceKind(kind)) {
    if (slot == 2)
      return false;
    if (slot != 1)
      return true;
    return stack.fuelBurnTime() > 0 || stack.is(Items::BUCKET);
  }
  if (kind == ContainerKind::Crafter) {
    return slot >= 0 && slot < 9;
  }
  if (kind == ContainerKind::ShulkerBox) {
    return !isShulkerBoxItem(stack);
  }
  (void)slot;
  return true;
}

bool isCompostableItemId(std::string_view itemId) noexcept {
  return composterChanceForItem(itemId) > 0.0f;
}

float composterChanceForItem(std::string_view itemId) noexcept {
  const Item *item = itemByName(itemId);
  if (!item)
    return -1.0f;
  const float c = item->compostChance();
  return c > 0.0f ? c : -1.0f;
}

bool isChestBlockState(const BlockState &state) noexcept {
  return !state.is(Blocks::ENDER_CHEST) &&
         (state.block().isChest() || isCopperChestBlockState(state));
}

bool isCopperChestBlockState(const BlockState &state) noexcept {
  return state.is(Blocks::COPPER_CHEST) ||
         state.is(Blocks::EXPOSED_COPPER_CHEST) ||
         state.is(Blocks::WEATHERED_COPPER_CHEST) ||
         state.is(Blocks::OXIDIZED_COPPER_CHEST) ||
         state.is(Blocks::WAXED_COPPER_CHEST) ||
         state.is(Blocks::WAXED_EXPOSED_COPPER_CHEST) ||
         state.is(Blocks::WAXED_WEATHERED_COPPER_CHEST) ||
         state.is(Blocks::WAXED_OXIDIZED_COPPER_CHEST);
}

bool canChestsConnectStates(const BlockState &a, const BlockState &b) noexcept {
  if (!isChestBlockState(a) || !isChestBlockState(b))
    return false;
  if (a.sameBlock(b))
    return true;
  return isCopperChestBlockState(a) && isCopperChestBlockState(b);
}

Direction chestConnectedDir(const BlockState &state) noexcept {
  const Direction facing =
      directionFromString(state.getView("facing", "north"));
  return state.getView("type", "single") == "left"
             ? horizontalClockWise(facing)
             : horizontalCounterClockWise(facing);
}

Pos chestConnectedPos(Pos pos, const BlockState &state) noexcept {
  return pos.relative(chestConnectedDir(state));
}

// ---------------------------------------------------------------------------
// ContainerInventory
// ---------------------------------------------------------------------------

ContainerInventory::ContainerInventory(ContainerKind containerKind,
                                       int slotCount)
    : kind(containerKind),
      items(static_cast<std::size_t>(
          slotCount >= 0 ? slotCount
                         : defaultSlotCountForContainerKind(containerKind))) {}

int ContainerInventory::maxStackSize(const ItemStack &stack) const noexcept {
  return containerEffectiveMaxStack(stack, maxStackSize());
}

const ItemStack &ContainerInventory::getItem(int slot) const noexcept {
  static const ItemStack kEmpty{};
  if (slot < 0 || slot >= size())
    return kEmpty;
  return items[static_cast<std::size_t>(slot)];
}

void ContainerInventory::setItem(int slot, const ItemStack &stack) {
  if (slot < 0 || slot >= size())
    return;
  if (stack.empty()) {
    items[static_cast<std::size_t>(slot)] = {};
  } else {
    if (kind == ContainerKind::Crafter && slot >= 0 && slot < 9) {
      disabledSlotMask &= static_cast<std::uint16_t>(~(1u << slot));
    }
    ItemStack clamped = stack;
    const int maxS = maxStackSize(clamped);
    if (clamped.count > maxS)
      clamped.count = maxS;
    items[static_cast<std::size_t>(slot)] = std::move(clamped);
  }
  markMutated();
}

void ContainerInventory::restoreLoadedItem(int slot, ItemStack stack) {
  if (slot < 0 || slot >= size())
    return;
  items[static_cast<std::size_t>(slot)] =
      stack.empty() ? ItemStack{} : std::move(stack);
  markMutated();
}

ItemStack ContainerInventory::removeItem(int slot, int amount) {
  if (slot < 0 || slot >= size() || amount <= 0)
    return {};
  ItemStack &slotStack = items[static_cast<std::size_t>(slot)];
  if (slotStack.empty())
    return {};
  const int take = std::min(amount, slotStack.count);
  ItemStack result = slotStack;
  result.count = take;
  slotStack.count -= take;
  if (slotStack.count <= 0)
    slotStack = {};
  markMutated();
  return result;
}

ItemStack ContainerInventory::removeItemNoUpdate(int slot) {
  if (slot < 0 || slot >= size())
    return {};
  ItemStack &slotStack = items[static_cast<std::size_t>(slot)];
  if (slotStack.empty())
    return {};
  ItemStack out = std::move(slotStack);
  slotStack = {};
  markMutated();
  return out;
}

void ContainerInventory::markMutated() noexcept {
  if (++modCount == 0)
    modCount = 1;
}

void ContainerInventory::refreshSummary() const noexcept {
  if (cachedSummaryMod_ == modCount)
    return;
  cachedSummary_ = computeContainerSummary(items, maxStackSize());
  cachedSummaryMod_ = modCount;
}

bool ContainerInventory::isEmpty() const noexcept {
  refreshSummary();
  return cachedSummary_.empty;
}

bool ContainerInventory::isInventoryFull() const noexcept {
  refreshSummary();
  return cachedSummary_.full;
}

int ContainerInventory::occupiedSlotCount() const noexcept {
  refreshSummary();
  return cachedSummary_.occupied;
}

int ContainerInventory::fullSlotCount() const noexcept {
  refreshSummary();
  return cachedSummary_.fullCount;
}

int ContainerInventory::singleComparatorSignal() const noexcept {
  refreshSummary();
  return cachedSummary_.comparatorSignal;
}

bool ContainerInventory::isSlotDisabled(int slot) const noexcept {
  return slot >= 0 && slot < 9 &&
         ((disabledSlotMask & static_cast<std::uint16_t>(1u << slot)) != 0);
}

bool ContainerInventory::slotCanBeDisabled(int slot) const noexcept {
  return slot >= 0 && slot < 9 && getItem(slot).empty();
}

void ContainerInventory::setSlotDisabled(int slot, bool disabled) noexcept {
  if (!slotCanBeDisabled(slot))
    return;
  const std::uint16_t bit = static_cast<std::uint16_t>(1u << slot);
  const bool currentlyDisabled = (disabledSlotMask & bit) != 0;
  if (currentlyDisabled != disabled) {
    if (disabled)
      disabledSlotMask |= bit;
    else
      disabledSlotMask &= static_cast<std::uint16_t>(~bit);
    markMutated();
  }
}

int ContainerInventory::crafterAnalogSignal() const noexcept {
  int count = 0;
  for (int i = 0; i < 9; ++i) {
    if (!getItem(i).empty() || isSlotDisabled(i))
      ++count;
  }
  return count;
}

bool ContainerInventory::canPlaceItem(int slot,
                                      const ItemStack &stack) const noexcept {
  if (kind == ContainerKind::BrewingStand) {
    if (!containerCanPlaceItemBasic(kind, slot, stack))
      return false;
    if (slot >= 0 && slot <= 2)
      return getItem(slot).empty();
    return true;
  }
  if (isFurnaceKind(kind)) {
    if (!containerCanPlaceItemBasic(kind, slot, stack))
      return false;
    if (slot == 1 && stack.is(Items::BUCKET))
      return !getItem(1).is(Items::BUCKET);
    return true;
  }
  if (kind == ContainerKind::Crafter) {
    if (slot < 0 || slot >= 9 || isSlotDisabled(slot))
      return false;
    const ItemStack &slotStack = getItem(slot);
    if (slotStack.empty())
      return true;
    const int curSize = slotStack.count;
    if (curSize >= containerEffectiveMaxStack(slotStack, maxStackSize()))
      return false;
    for (int i = slot + 1; i < 9; ++i) {
      if (isSlotDisabled(i))
        continue;
      const ItemStack &other = getItem(i);
      if (other.empty() ||
          (other.count < curSize && other.isSameItemSameComponents(slotStack))) {
        return false;
      }
    }
    return true;
  }
  return containerCanPlaceItemBasic(kind, slot, stack);
}

} // namespace tuff::sim
