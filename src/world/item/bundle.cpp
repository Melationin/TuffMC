#include "tuff/world/item/bundle.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"

#include <algorithm>
#include <cstddef>
#include <string_view>
#include <utility>

namespace tuff {
namespace {

constexpr int kMaxBundleRecursionDepth = 16;

int bundleOccupancyImpl(const ItemStack &bundle, int depth);

int bundleItemWeightImpl(const ItemStack &stack, int depth) {
  if (stack.empty())
    return 0;
  if (isBundleItem(stack) ||
      (stack.components && !stack.components->bundleContents.empty())) {
    return kBundleNestingWeight + bundleOccupancyImpl(stack, depth + 1);
  }
  if (stack.components) {
    if (const auto it = stack.components->extraComponents.find("minecraft:bees");
        it != stack.components->extraComponents.end() && it->second.isList() &&
        !it->second.asList().empty()) {
      return kBundleMaxWeight;
    }
  }
  const int maxStack = std::max(1, stack.maxStackSize());
  return std::max(1, kBundleMaxWeight / maxStack);
}

int bundleOccupancyImpl(const ItemStack &bundle, int depth) {
  if (bundle.empty() || !bundle.components ||
      bundle.components->bundleContents.empty()) {
    return 0;
  }
  if (depth >= kMaxBundleRecursionDepth)
    return kBundleMaxWeight;
  int total = 0;
  for (const ItemStack &inner : bundle.components->bundleContents) {
    if (inner.empty())
      continue;
    const int unitWeight = bundleItemWeightImpl(inner, depth);
    total += unitWeight * std::max(1, inner.count);
    if (total > kBundleMaxWeight * 16)
      return total;
  }
  return total;
}

bool isShulkerBoxItem(const ItemStack &item) {
  const Item *meta = item.item();
  if (!meta)
    return false;
  if (const Block *primary = meta->primaryBlock();
      primary && primary->isShulkerBox()) {
    return true;
  }
  const std::string_view id = item.id();
  return id == "minecraft:shulker_box" || id.ends_with("_shulker_box");
}

int findMatchingStackIndex(const std::vector<ItemStack> &contents,
                           const ItemStack &toAdd) {
  if (toAdd.maxStackSize() <= 1)
    return -1;
  for (std::size_t i = 0; i < contents.size(); ++i) {
    if (contents[i].isSameItemSameComponents(toAdd))
      return static_cast<int>(i);
  }
  return -1;
}

} // namespace

bool isBundleItem(const ItemStack &stack) {
  return !stack.empty() && stack.item() != nullptr &&
         stack.item()->behavior() == ItemBehaviorKind::Bundle;
}

int bundleItemWeight(const ItemStack &stack) {
  return bundleItemWeightImpl(stack, 0);
}

int bundleOccupancy(const ItemStack &bundle) {
  return bundleOccupancyImpl(bundle, 0);
}

bool bundleCanInsertItem(const ItemStack &item) {
  return !item.empty() && !isShulkerBoxItem(item);
}

int bundleTryInsert(ItemStack &bundle, ItemStack &inserted) {
  if (&bundle == &inserted || !isBundleItem(bundle) ||
      !bundleCanInsertItem(inserted)) {
    return 0;
  }
  const int itemWeight = bundleItemWeight(inserted);
  if (itemWeight <= 0)
    return 0;
  const int remainingWeight =
      std::max(0, kBundleMaxWeight - bundleOccupancy(bundle));
  const int maxAdd = remainingWeight / itemWeight;
  const int amountToAdd = std::min(inserted.count, maxAdd);
  if (amountToAdd <= 0)
    return 0;

  std::vector<ItemStack> contents =
      bundle.components ? bundle.components->bundleContents
                        : std::vector<ItemStack>{};

  const int matchIndex = findMatchingStackIndex(contents, inserted);
  if (matchIndex >= 0) {
    ItemStack merged = std::move(contents[static_cast<std::size_t>(matchIndex)]);
    contents.erase(contents.begin() + matchIndex);
    merged.count += amountToAdd;
    contents.insert(contents.begin(), std::move(merged));
  } else {
    ItemStack split = inserted;
    split.count = amountToAdd;
    contents.insert(contents.begin(), std::move(split));
  }

  inserted.count -= amountToAdd;
  if (inserted.count <= 0)
    inserted = {};

  bundle = withItemBundleContents(std::move(bundle), std::move(contents));
  return amountToAdd;
}

ItemStack bundleRemoveOne(ItemStack &bundle, int selectedIndex) {
  if (!isBundleItem(bundle) || !bundle.components ||
      bundle.components->bundleContents.empty()) {
    return {};
  }
  std::vector<ItemStack> contents = bundle.components->bundleContents;
  const int removeIndex =
      (selectedIndex >= 0 &&
       selectedIndex < static_cast<int>(contents.size()))
          ? selectedIndex
          : 0;
  ItemStack removed = std::move(contents[static_cast<std::size_t>(removeIndex)]);
  contents.erase(contents.begin() + removeIndex);
  bundle = withItemBundleContents(std::move(bundle), std::move(contents));
  return removed;
}

std::vector<ItemStack> bundleDropAll(ItemStack &bundle) {
  if (!isBundleItem(bundle) || !bundle.components ||
      bundle.components->bundleContents.empty()) {
    return {};
  }
  std::vector<ItemStack> dropped = bundle.components->bundleContents;
  bundle = withItemBundleContents(std::move(bundle), {});
  return dropped;
}

bool bundleHandleSlotClick(ItemStack &carried, ItemStack &slotStack,
                           bool rightClick, int selectedIndex) {
  // 1. Carried item is a bundle (`BundleItem.overrideStackedOnOther`).
  if (isBundleItem(carried)) {
    if (!slotStack.empty()) {
      (void)bundleTryInsert(carried, slotStack);
      return true;
    }
    if (rightClick) {
      ItemStack removed = bundleRemoveOne(carried, selectedIndex);
      if (!removed.empty())
        slotStack = std::move(removed);
      return true;
    }
    return false;
  }

  // 2. Slot item is a bundle (`BundleItem.overrideOtherStackedOnMe`).
  if (isBundleItem(slotStack)) {
    if (!rightClick && !carried.empty()) {
      (void)bundleTryInsert(slotStack, carried);
      return true;
    }
    if (rightClick && carried.empty()) {
      ItemStack removed = bundleRemoveOne(slotStack, selectedIndex);
      if (!removed.empty())
        carried = std::move(removed);
      return true;
    }
    return false;
  }

  return false;
}

} // namespace tuff
