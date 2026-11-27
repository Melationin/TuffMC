#include "redstone/world/entity/mob/piglin_bartering.hpp"

#include "redstone/world/block/block.hpp"
#include "redstone/world/block/block_tags.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_tags.hpp"
#include "redstone/world/level/engine.hpp"
#include "redstone/world/loot/loot_context.hpp"
#include "redstone/world/loot/loot_table.hpp"
#include "redstone/world/loot/loot_table_registry.hpp"

#include <stdexcept>
#include <string_view>

namespace redstone {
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
  return !stack.empty() && stack.id == "minecraft:gold_ingot";
}

bool isPiglinLoved(const ItemStack &stack) {
  if (stack.empty())
    return false;
  return itemHasTag(stack.id, "minecraft:piglin_loved").value_or(false);
}

bool isPiglinFood(const ItemStack &stack) {
  if (stack.empty())
    return false;
  return itemHasTag(stack.id, "minecraft:piglin_food").value_or(false);
}

bool isPiglinSafeArmor(const ItemStack &stack) {
  if (stack.empty())
    return false;
  return itemHasTag(stack.id, "minecraft:piglin_safe_armor").value_or(false);
}

bool isWearingGold(const LivingEntity &entity) {
  for (EquipmentSlot slot : {EquipmentSlot::Head, EquipmentSlot::Chest,
                             EquipmentSlot::Legs, EquipmentSlot::Feet}) {
    if (isPiglinSafeArmor(entity.getItemBySlot(slot)))
      return true;
  }
  return false;
}

bool isPiglinRepellent(const BlockState &state) {
  if (!blockHasTag(state, "minecraft:piglin_repellents").value_or(false))
    return false;
  if (state.is(Blocks::SOUL_CAMPFIRE))
    return litOf(state);
  return true;
}

bool isGuardedByPiglins(const BlockState &state) {
  return blockHasTag(state, "minecraft:guarded_by_piglins").value_or(false);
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

} // namespace redstone
