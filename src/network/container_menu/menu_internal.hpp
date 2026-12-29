#pragma once
// 容器/工作台/功能站/交易界面子系统内部共享辅助工具与点击上下文。
#include "network/session_internal.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/recipe.hpp"
#include <cstdint>
#include <vector>

namespace tuff::net {

struct MenuClick {
  int cid = 0, clientStateId = 0, slotNum = 0, buttonNum = 0, input = 0;
  std::vector<std::pair<int, HashedStack>> changedSlots;
  HashedStack clientCarried;
};

struct MenuClickContext {
  ResolvedContainerView view;
  bool isPlayerInv = false;
  StationMenuKind stationKind = StationMenuKind::None;
  bool isEnchantmentMenu = false;
  bool isMerchantMenu = false;
  bool isCraftingMenu = false;
  bool isBeaconMenu = false;
  int externalCount = 0;
  int totalSlots = 0;
  bool creativeMode = false;
  bool containerMutated = false;
  bool slot0Mutated = false;
  int throwButtonNum = 0;
  int *qcMode = nullptr;
  int *qcEvent = nullptr;
  std::vector<int> *qcSlots = nullptr;
};

namespace menu_internal {

inline bool isTransientStationMenu(StationMenuKind kind) noexcept {
  return kind == StationMenuKind::Anvil ||
         kind == StationMenuKind::Grindstone ||
         kind == StationMenuKind::Stonecutter ||
         kind == StationMenuKind::Smithing ||
         kind == StationMenuKind::Loom ||
         kind == StationMenuKind::Cartography;
}

inline int stationResultSlot(StationMenuKind kind) noexcept {
  switch (kind) {
  case StationMenuKind::Anvil:
  case StationMenuKind::Grindstone:
  case StationMenuKind::Cartography:
    return 2;
  case StationMenuKind::Stonecutter:
    return 1;
  case StationMenuKind::Smithing:
  case StationMenuKind::Loom:
    return 3;
  default:
    return -1;
  }
}

bool smithingTemplateAccepts(const ItemStack &st);
bool smithingBaseAccepts(const ItemStack &st);
bool smithingAdditionAccepts(const ItemStack &st);
bool stonecutterAcceptsInput(const ItemStack &st);
bool isLoomDyeItem(const ItemStack &st);
bool isLoomPatternItem(const ItemStack &st);
std::optional<int> mapIdOfStack(const ItemStack &st);
ItemStack computeCrafterPreview(const ResolvedContainerView &view);

inline std::uint64_t viewModSignature(const ResolvedContainerView &view) {
  const std::uint64_t a = view.first ? view.first->modCount : 0;
  const std::uint64_t b = view.second ? view.second->modCount : 0;
  return a ^ (b * 0x9e3779b97f4a7c15ull);
}

inline bool isFurnaceType(BlockEntityType t) {
  return AbstractFurnaceBlockEntity::matchesType(t);
}

inline RecipeKind furnaceRecipeKind(BlockEntityType t) {
  if (t == BlockEntityType::BlastFurnace)
    return RecipeKind::Blasting;
  if (t == BlockEntityType::Smoker)
    return RecipeKind::Smoking;
  return RecipeKind::Smelting;
}

inline bool canEquipInPlayerArmorSlot(int menuSlot, const ItemStack &st) {
  if (st.empty())
    return false;
  const Item *it = st.item();
  if (!it)
    return false;
  const EquipSlotKind eq = it->equipSlot();
  switch (menuSlot) {
  case 5:
    return eq == EquipSlotKind::Head || st.is(Items::CARVED_PUMPKIN) ||
           it->behavior() == ItemBehaviorKind::PlayerHead;
  case 6:
    return eq == EquipSlotKind::Chest;
  case 7:
    return eq == EquipSlotKind::Legs;
  case 8:
    return eq == EquipSlotKind::Feet;
  default:
    return false;
  }
}

inline bool isShulkerBoxItem(const ItemStack &st) {
  return !st.empty() && st.item() != nullptr &&
         vanillaTagBundle()->hasTag(*st.item(), ItemTag::ShulkerBoxes);
}

inline bool canMergeStacks(const ItemStack &a, const ItemStack &b) {
  return !a.empty() && !b.empty() && a.isSameItemSameComponents(b) &&
         a.count < a.maxStackSize();
}

bool canPlaceInStationSlot(BlockEntityType type, int menuSlot,
                           const ItemStack &st);

} // namespace menu_internal
using namespace menu_internal;

} // namespace tuff::net
