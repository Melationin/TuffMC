#include "tuff/world/entity/mob/piglin_bartering.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/entity/mob/piglin_bartering.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <stdexcept>
#include <string_view>

namespace tuff {
namespace {

constexpr std::string_view kPiglinBarteringTableId =
    "minecraft:gameplay/piglin_bartering";

} // namespace

ItemStack rollPiglinBarterLoot(Random &random) {
  const LootTable *table =
      defaultLootTableRegistry().find(kPiglinBarteringTableId);
  if (!table) {
    throw std::runtime_error(
        "missing default loot table: minecraft:gameplay/piglin_bartering");
  }
  LootParams params;
  params.legacyRandom = &random;
  const std::vector<ItemStack> items = table->getRandomItems(params);
  return items.empty() ? ItemStack{} : items.front();
}

std::vector<ItemStack> rollPiglinBarterLoot(World &world, Entity *piglin) {
  const LootTable *table = world.lootTables().find(kPiglinBarteringTableId);
  if (!table) {
    throw std::runtime_error(
        "missing loot table: minecraft:gameplay/piglin_bartering");
  }
  LootParams params;
  params.world = &world;
  params.thisEntity = piglin;
  return table->getRandomItems(params);
}

bool isPiglinBarterCurrency(const ItemStack &stack) {
  return !stack.empty() && stack.is(Items::GOLD_INGOT);
}

bool isPiglinLoved(const ItemStack &stack) {
  if (stack.empty())
    return false;
  return itemHasTag(stack.id(), "minecraft:piglin_loved").value_or(false);
}

bool isPiglinFood(const ItemStack &stack) {
  if (stack.empty())
    return false;
  return itemHasTag(stack.id(), "minecraft:piglin_food").value_or(false);
}

bool isPiglinSafeArmor(const ItemStack &stack) {
  if (stack.empty())
    return false;
  return itemHasTag(stack.id(), "minecraft:piglin_safe_armor").value_or(false);
}

bool isWearingGold(const LivingEntity &entity) {
  for (EquipmentSlot slot : {EquipmentSlot::Head, EquipmentSlot::Chest,
                             EquipmentSlot::Legs, EquipmentSlot::Feet}) {
    if (isPiglinSafeArmor(entity.getItemBySlot(slot)))
      return true;
  }
  return false;
}

bool isPiglinRepellent(const WorldTagBundle &tags, const BlockState &state) {
  if (!tags.hasTag(state, BlockTag::PiglinRepellents))
    return false;
  if (state.is(Blocks::SOUL_CAMPFIRE))
    return litOf(state);
  return true;
}

bool isPiglinRepellent(const World &world, const BlockState &state) {
  return isPiglinRepellent(world.tagBundle(), state);
}

bool isPiglinRepellent(const BlockState &state) {
  return isPiglinRepellent(*vanillaTagBundle(), state);
}

bool isGuardedByPiglins(const WorldTagBundle &tags, const BlockState &state) {
  return tags.hasTag(state, BlockTag::GuardedByPiglins);
}

bool isGuardedByPiglins(const World &world, const BlockState &state) {
  return isGuardedByPiglins(world.tagBundle(), state);
}

bool isGuardedByPiglins(const BlockState &state) {
  return isGuardedByPiglins(*vanillaTagBundle(), state);
}

bool isPiglinWeaponItem(const Item &item) noexcept {
  switch (item.behavior()) {
  case ItemBehaviorKind::Sword:
  case ItemBehaviorKind::Axe:
  case ItemBehaviorKind::Crossbow:
  case ItemBehaviorKind::Bow:
  case ItemBehaviorKind::Trident:
  case ItemBehaviorKind::Spear:
  case ItemBehaviorKind::Mace:
    return true;
  default:
    return item.attackDamageBonus() > 0.0f;
  }
}

} // namespace tuff
