#include "tuff/world/item/bundle.hpp"

#include "tuff/core/tag_registry.hpp"
#include "tuff/world/item/item.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace tuff {
namespace {

constexpr int kMaxBundleRecursionDepth = 16;

// A common denominator for 1/16 and every supported stack size (1..99).
// Five base-2^32 limbs store lcm(1, ..., 99) in portable C++20.
using Weight = std::array<std::uint32_t, 5>;
constexpr Weight kFullWeight{0xcc, 0xe3c7d6c0, 0xf418730e, 0xd656fd0b,
                             0x0ed388c0};
constexpr Weight kOverflowWeight{0xffffffff, 0xffffffff, 0xffffffff,
                                 0xffffffff, 0xffffffff};

constexpr Weight fractionOfBundle(std::uint32_t denominator) {
  Weight weight = kFullWeight;
  std::uint64_t remainder = 0;
  for (auto &limb : weight) {
    const auto dividend = (remainder << 32) + limb;
    limb = static_cast<std::uint32_t>(dividend / denominator);
    remainder = dividend % denominator;
  }
  return weight;
}

Weight scaledWeight(Weight weight, std::uint32_t count) {
  std::uint64_t carry = 0;
  for (auto it = weight.rbegin(); it != weight.rend(); ++it) {
    const auto product = static_cast<std::uint64_t>(*it) * count + carry;
    *it = static_cast<std::uint32_t>(product);
    carry = product >> 32;
  }
  return carry ? kOverflowWeight : weight;
}

Weight addWeight(Weight lhs, const Weight &rhs) {
  std::uint64_t carry = 0;
  for (std::size_t i = lhs.size(); i-- > 0;) {
    const auto sum = static_cast<std::uint64_t>(lhs[i]) + rhs[i] + carry;
    lhs[i] = static_cast<std::uint32_t>(sum);
    carry = sum >> 32;
  }
  return carry ? kOverflowWeight : lhs;
}

bool hasBundleContents(const ItemStack &stack) {
  return itemHasComponent(stack, "minecraft:bundle_contents");
}

Weight bundleOccupancyImpl(const ItemStack &bundle, int depth);

Weight bundleItemWeightImpl(const ItemStack &stack, int depth) {
  if (stack.empty())
    return {};
  if (hasBundleContents(stack)) {
    return addWeight(fractionOfBundle(16),
                     bundleOccupancyImpl(stack, depth + 1));
  }
  if (stack.components && !itemIsComponentRemoved(stack, "minecraft:bees")) {
    if (const nbt::Tag *bees = stack.components->getExtra(ComponentId::Bees);
        bees && bees->isList() && !bees->asList().empty()) {
      return kFullWeight;
    }
  }
  return fractionOfBundle(
      static_cast<std::uint32_t>(std::clamp(stack.maxStackSize(), 1, 99)));
}

Weight bundleOccupancyImpl(const ItemStack &bundle, int depth) {
  const auto *bc = bundle.components
                       ? bundle.components->get<ComponentId::BundleContents>()
                       : nullptr;
  if (!bc || bc->empty())
    return {};
  // A deeper chain already consumes a full bundle in nesting weight alone.
  if (depth >= kMaxBundleRecursionDepth)
    return kFullWeight;
  Weight total{};
  for (const ItemStack &inner : *bc) {
    if (!inner.empty()) {
      total = addWeight(total,
                        scaledWeight(bundleItemWeightImpl(inner, depth),
                                     static_cast<std::uint32_t>(inner.count)));
    }
  }
  return total;
}

int unitsThatFit(const Weight &capacity, const Weight &occupied,
                 const Weight &unit, int limit) {
  int low = 0;
  while (low < limit) {
    const int mid = low + (limit - low + 1) / 2;
    if (addWeight(occupied, scaledWeight(unit, static_cast<std::uint32_t>(mid))) <=
        capacity)
      low = mid;
    else
      limit = mid - 1;
  }
  return low;
}

int weightInDisplayUnits(const Weight &weight) {
  return unitsThatFit(weight, {}, fractionOfBundle(kBundleMaxWeight),
                      kBundleMaxWeight);
}

bool isShulkerBoxItem(const ItemStack &item) {
  return !item.empty() && item.item() != nullptr &&
         vanillaTagBundle()->hasTag(*item.item(), ItemTag::ShulkerBoxes);
}

int findMatchingStackIndex(const std::vector<ItemStack> &contents,
                           const ItemStack &toAdd) {
  if (toAdd.maxStackSize() <= 1 || toAdd.isDamaged())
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
         stack.item()->behavior() == ItemBehaviorKind::Bundle &&
         hasBundleContents(stack);
}

int bundleItemWeight(const ItemStack &stack) {
  if (stack.empty())
    return 0;
  if (hasBundleContents(stack))
    return kBundleNestingWeight + bundleOccupancy(stack);
  return weightInDisplayUnits(bundleItemWeightImpl(stack, 0));
}

int bundleOccupancy(const ItemStack &bundle) {
  return hasBundleContents(bundle)
             ? weightInDisplayUnits(bundleOccupancyImpl(bundle, 0))
             : 0;
}

bool bundleCanInsertItem(const ItemStack &item) {
  return !item.empty() && !isShulkerBoxItem(item);
}

int bundleTryInsert(ItemStack &bundle, ItemStack &inserted) {
  if (&bundle == &inserted || !hasBundleContents(bundle) ||
      !bundleCanInsertItem(inserted)) {
    return 0;
  }
  const int amountToAdd = unitsThatFit(
      kFullWeight, bundleOccupancyImpl(bundle, 0),
      bundleItemWeightImpl(inserted, 0),
      std::min(inserted.count, 99));
  if (amountToAdd <= 0)
    return 0;

  const auto *existingBc =
      bundle.components ? bundle.components->get<ComponentId::BundleContents>()
                        : nullptr;
  std::vector<ItemStack> contents =
      existingBc ? *existingBc : std::vector<ItemStack>{};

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
  const auto *bc = bundle.components
                       ? bundle.components->get<ComponentId::BundleContents>()
                       : nullptr;
  if (!hasBundleContents(bundle) || !bc || bc->empty()) {
    return {};
  }
  std::vector<ItemStack> contents = *bc;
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
  const auto *bc = bundle.components
                       ? bundle.components->get<ComponentId::BundleContents>()
                       : nullptr;
  if (!hasBundleContents(bundle) || !bc || bc->empty()) {
    return {};
  }
  std::vector<ItemStack> dropped = *bc;
  bundle = withItemBundleContents(std::move(bundle), {});
  return dropped;
}

bool bundleHandleSlotClick(ItemStack &carried, ItemStack &slotStack,
                           bool rightClick, int selectedIndex) {
  if (isBundleItem(carried)) {
    if (!rightClick && !slotStack.empty()) {
      (void)bundleTryInsert(carried, slotStack);
      return true;
    }
    if (rightClick && slotStack.empty()) {
      slotStack = bundleRemoveOne(carried, selectedIndex);
      return true;
    }
  }

  if (isBundleItem(slotStack)) {
    if (!rightClick && !carried.empty()) {
      (void)bundleTryInsert(slotStack, carried);
      return true;
    }
    if (rightClick && carried.empty()) {
      carried = bundleRemoveOne(slotStack, selectedIndex);
      return true;
    }
  }
  return false;
}

} // namespace tuff
